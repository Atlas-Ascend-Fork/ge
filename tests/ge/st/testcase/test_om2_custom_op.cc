/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software; you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

// 自定义算子 OM2 打包端到端 ST，覆盖四场景矩阵：
// 无自定义算子（纯内置基线）/ 仅回调式 / 仅声明式 / 声明式+回调式混合。
// 链路：构图 → TaskDef → CapabilityCheck 放行 → 注册（Annotated 走 BuildKernelRegistryForAnnotatedCustom）→
// codegen（按需 dispatch/reserved/刷新接线）→ 生成 pbody 源码并真实 g++ 编译成 SO → bin 收集 → zip 落盘。
// 生成码的任何引用/定义不一致（如 OpArgInfo 字段层级错误）都会在 g++ 编译阶段暴露，
// 是自定义算子各形态生成产物可编译性的常驻防护。
//
// 声明式场景依赖 CapabilityCheck 不拦截 kAnnotatedArgs 的分支形态
// （拦截存在时正向用例返回 UNSUPPORTED 而失败）。

#include <gtest/gtest.h>
#include <algorithm>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include "framework/common/helper/om2_package_helper.h"
#include "framework/common/zip_archive_reader.h"
#include "framework/common/json_file.h"
#include "framework/om2/model_data/gert_model_data.h"
#include "common/model/ge_model.h"
#include "common/model/ge_root_model.h"
#include "common/env_path.h"
#include "common/opskernel/ops_kernel_info_types.h"
#include "init_ge.h"
#include "mmpa/mmpa_api.h"
#include "ge/ge_ir_build.h"
#include "graph/debug/ge_attr_define.h"
#include "graph/ge_local_context.h"
#include "graph/custom_op.h"
#include "graph/custom_op/args_refresh.h"
#include "graph/custom_op_factory.h"
#include "graph/op_kernel_bin.h"
#include "graph/utils/file_utils.h"
#include "graph/utils/graph_utils.h"
#include "graph/utils/tensor_utils.h"
#include "ge_runtime_stub/include/common/share_graph.h"
#include "ge_runtime_stub/include/faker/ge_model_builder.h"
#include "ge_runtime_stub/include/faker/custom_taskdef_faker.h"
#include "ge_runtime_stub/include/faker/aicore_taskdef_faker.h"

namespace {
using namespace ge;

// 与 test_om2.cc 同款：测试侧注入 -O0 编译选项，加速打包用例中 csrc→so 的 make 编译
class ScopedGraphOptions {
 public:
  explicit ScopedGraphOptions(const std::map<std::string, std::string> &options)
      : old_options_(GetThreadLocalContext().GetAllGraphOptions()) {
    GetThreadLocalContext().SetGraphOption(options);
  }
  ~ScopedGraphOptions() {
    GetThreadLocalContext().SetGraphOption(old_options_);
  }

 private:
  std::map<std::string, std::string> old_options_;
};

const std::map<std::string, std::string> kFastOm2BuildOptions = {
    {"ge.buildConfig", "make -s CXXFLAGS='-std=c++17 -O0 -fPIC'"}};

const char *const kAnnotatedOpType = "TestAnnotatedCustomOp";
const char *const kCallbackOpType = "TestCallbackCustomOp";

// stub 实现：打包链路只经 CustomOpFactory 取实例做能力判定（非 Python provider 即放行），
// Annotated 形态不回调任何算子接口（DeclareLaunchArgs 属前端任务生成期，不在本链路），
// 故最小实现 BaseCustomOp 即可
class TestAnnotatedCustomOp : public BaseCustomOp {};

// Callback 形态 stub：EagerExecuteOp + ArgsUpdater（打包/codegen 链路只判定能力与策略，
// 加载/执行期回调不在本用例范围），不实现 PortableOp——kernel 由算子 so 自管形态
class TestCallbackCustomOp : public EagerExecuteOp, public ArgsUpdater {
 public:
  graphStatus Execute(gert::EagerOpExecutionContext *ctx) override {
    (void)ctx;
    return SUCCESS;
  }

  graphStatus UpdateHostArgs(gert::UpdateArgsContext *ctx) override {
    (void)ctx;
    return GRAPH_SUCCESS;
  }
};

NodePtr AddDataNode(const ComputeGraphPtr &graph, const std::string &name, const int64_t index,
                    const GeTensorDesc &tensor_desc) {
  auto data_desc = std::make_shared<OpDesc>(name, DATA);
  (void)data_desc->AddInputDesc(tensor_desc);
  (void)data_desc->AddOutputDesc(tensor_desc);
  AttrUtils::SetInt(data_desc, ATTR_NAME_INDEX, index);
  return graph->AddNode(data_desc);
}

// 自定义算子节点：两输入一输出（x0/x1 → out_name），IR 输入输出描述齐全
NodePtr AddCustomNode(const ComputeGraphPtr &graph, const std::string &name, const std::string &op_type,
                      const std::string &out_name, const GeTensorDesc &tensor_desc) {
  auto op_desc = std::make_shared<OpDesc>(name, op_type);
  (void)op_desc->AddInputDesc("x0", tensor_desc);
  (void)op_desc->AddInputDesc("x1", tensor_desc);
  (void)op_desc->AddOutputDesc(out_name, tensor_desc);
  op_desc->AppendIrInput("x0", kIrInputRequired);
  op_desc->AppendIrInput("x1", kIrInputRequired);
  op_desc->AppendIrOutput(out_name, kIrOutputRequired);
  return graph->AddNode(op_desc);
}

NodePtr AddNetOutputNode(const ComputeGraphPtr &graph, const size_t input_num, const GeTensorDesc &tensor_desc) {
  auto netoutput_desc = std::make_shared<OpDesc>("netoutput", NETOUTPUT);
  for (size_t i = 0U; i < input_num; ++i) {
    (void)netoutput_desc->AddInputDesc(tensor_desc);
  }
  return graph->AddNode(netoutput_desc);
}

ComputeGraphPtr BuildSingleCustomOpGraph(const char *const op_type) {
  auto graph = std::make_shared<ComputeGraph>("single_custom_op_graph");
  GeTensorDesc tensor_desc(GeShape({2, 2, 2}), FORMAT_ND, DT_FLOAT);
  const auto data0 = AddDataNode(graph, "data0", 0, tensor_desc);
  const auto data1 = AddDataNode(graph, "data1", 1, tensor_desc);
  const auto custom_node = AddCustomNode(graph, "custom_op", op_type, "y", tensor_desc);
  auto netoutput = AddNetOutputNode(graph, 1U, tensor_desc);

  GraphUtils::AddEdge(data0->GetOutDataAnchor(0), custom_node->GetInDataAnchor(0));
  GraphUtils::AddEdge(data1->GetOutDataAnchor(0), custom_node->GetInDataAnchor(1));
  GraphUtils::AddEdge(custom_node->GetOutDataAnchor(0), netoutput->GetInDataAnchor(0));
  netoutput->GetOpDesc()->SetSrcName({"custom_op"});
  netoutput->GetOpDesc()->SetSrcIndex({0});
  graph->TopologicalSorting();
  return graph;
}

// 混合形态图（并行两支，输入均来自 DATA 节点——与 Callback 变体 UT 已验证形态一致；
// 级联拓扑 custom→custom 中间边会触发 Callback 取址两路口径分歧，见 B3 一致性断言，另行跟进）：
// data0/data1 → custom_annotated(x0,x1→y) → netoutput.0
// data2/data3 → custom_callback(x0,x1→z)  → netoutput.1
ComputeGraphPtr BuildMixedCustomOpGraph() {
  auto graph = std::make_shared<ComputeGraph>("mixed_custom_op_graph");
  GeTensorDesc tensor_desc(GeShape({2, 2, 2}), FORMAT_ND, DT_FLOAT);
  const auto data0 = AddDataNode(graph, "data0", 0, tensor_desc);
  const auto data1 = AddDataNode(graph, "data1", 1, tensor_desc);
  const auto data2 = AddDataNode(graph, "data2", 2, tensor_desc);
  const auto data3 = AddDataNode(graph, "data3", 3, tensor_desc);
  const auto annotated_node = AddCustomNode(graph, "custom_annotated", kAnnotatedOpType, "y", tensor_desc);
  const auto callback_node = AddCustomNode(graph, "custom_callback", kCallbackOpType, "z", tensor_desc);
  auto netoutput = AddNetOutputNode(graph, 2U, tensor_desc);

  GraphUtils::AddEdge(data0->GetOutDataAnchor(0), annotated_node->GetInDataAnchor(0));
  GraphUtils::AddEdge(data1->GetOutDataAnchor(0), annotated_node->GetInDataAnchor(1));
  GraphUtils::AddEdge(annotated_node->GetOutDataAnchor(0), netoutput->GetInDataAnchor(0));
  GraphUtils::AddEdge(data2->GetOutDataAnchor(0), callback_node->GetInDataAnchor(0));
  GraphUtils::AddEdge(data3->GetOutDataAnchor(0), callback_node->GetInDataAnchor(1));
  GraphUtils::AddEdge(callback_node->GetOutDataAnchor(0), netoutput->GetInDataAnchor(1));
  netoutput->GetOpDesc()->SetSrcName({"custom_annotated", "custom_callback"});
  netoutput->GetOpDesc()->SetSrcIndex({0, 0});
  graph->TopologicalSorting();
  return graph;
}

// 按 task 精准同步 kernel_name：经 context.op_index 回查所属节点的 _kernelname attr
// （FakeTbeBin 写入 "te_<optype>_12345_AicoreKernel" 并入 kernel store，
// Annotated 注册按 FindKernel(kernel_name) 取 bin，必须同名；多 custom 节点场景不可跨节点覆盖）
void SyncKernelNamePerTask(const GeModelPtr &ge_model) {
  const auto model_task_def = ge_model->GetModelTaskDefPtr();
  const auto &graph = ge_model->GetGraph();
  if ((model_task_def == nullptr) || (graph == nullptr)) {
    return;
  }
  for (int i = 0; i < model_task_def->task_size(); ++i) {
    auto *task_def = model_task_def->mutable_task(i);
    const auto op_index = task_def->kernel().context().op_index();
    for (const auto &node : graph->GetDirectNode()) {
      const auto &op_desc = node->GetOpDesc();
      if ((op_desc == nullptr) || (op_desc->GetId() != op_index)) {
        continue;
      }
      std::string kernel_name;
      if (AttrUtils::GetStr(op_desc, "_kernelname", kernel_name)) {
        task_def->mutable_kernel()->set_kernel_name(kernel_name);
      }
      break;
    }
  }
}

// 统一收尾：offset 布局、模型级属性、kernel_name 同步与 parent graph。
// custom_node_setup 对非 DATA/NETOUTPUT 节点追加形态专属属性（路由/策略），纯内置模型传空操作。
bool FinalizeRootModelForTest(const GeRootModelPtr &ge_root_model,
                              const std::function<void(const OpDescPtr &)> &custom_node_setup) {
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
      std::vector<int64_t> netoutput_offsets;
      for (size_t idx = 0U; idx < op_desc->GetInputsSize(); ++idx) {
        netoutput_offsets.push_back(static_cast<int64_t>(3072 + idx * 1024));
      }
      op_desc->SetInputOffset(netoutput_offsets);
    } else {
      op_desc->SetInputOffset(std::vector<int64_t>(op_desc->GetInputsSize(), 1024));
      op_desc->SetOutputOffset(std::vector<int64_t>(op_desc->GetOutputsSize(), 1024));
      custom_node_setup(op_desc);
    }
  }

  const auto ge_model = ge_root_model->GetSubgraphInstanceNameToModel().begin()->second;
  std::vector<uint8_t> weights_value(512, 1U);
  ge_model->SetWeight(Buffer::CopyFrom(weights_value.data(), weights_value.size()));
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, 2048);
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, weights_value.size());
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 1);
  // 辅流申报放行对照：统计为 0 不因辅流申报项拒绝
  (void)AttrUtils::SetInt(ge_model, ATTR_MODEL_EAGER_CUSTOM_OP_STREAM_NUM, 0);

  SyncKernelNamePerTask(ge_model);
  const auto parent_graph = std::make_shared<ComputeGraph>("root_g1");
  ge_model->GetGraph()->SetParentGraph(parent_graph);
  return true;
}

// 编译期由 CustomOpsKernelBuilder 写入的最终形态：custom 路由 + 显式策略属性
void ApplyCustomRouteAndMode(const OpDescPtr &op_desc, const CustomTaskArgsMode mode) {
  op_desc->SetOpKernelLibName(kCustomOpKernelLibName);
  op_desc->SetOpEngineName(kEngineNameCustom);
  (void)AttrUtils::SetInt(op_desc, ATTR_NAME_CUSTOM_TASK_ARGS_MODE, static_cast<int64_t>(mode));
}

// 单自定义算子模型：mode=kAnnotatedArgs 时传声明槽 args_format；mode=kUpdateCallback 时
// 与真实前端一致不设 args_format（FillBasicCustomKernelTask 不写，reserved 段独立累计）
GeRootModelPtr CreateSingleCustomOpRootModel(const char *const op_type, const CustomTaskArgsMode mode,
                                             const std::string &args_format) {
  auto graph = BuildSingleCustomOpGraph(op_type);
  gert::GeModelBuilder builder(graph);
  auto task_faker = gert::CustomTaskDefFaker("custom_op_stub");
  if (!args_format.empty()) {
    task_faker.ArgsFormat(args_format);
  }
  auto ge_root_model = builder.AddTaskDef("custom_op", task_faker).FakeTbeBin({"custom_op"}).BuildGeRootModel();
  if (ge_root_model == nullptr) {
    return nullptr;
  }
  if (!FinalizeRootModelForTest(ge_root_model,
                                [mode](const OpDescPtr &op_desc) { ApplyCustomRouteAndMode(op_desc, mode); })) {
    return nullptr;
  }
  return ge_root_model;
}

// 纯内置（无自定义算子）模型：与 test_om2.cc PrepareAicoreNodeOm2 同款构造
GeRootModelPtr CreateBuiltinAicoreRootModel() {
  auto graph = gert::ShareGraph::AicoreStaticGraph();
  graph->SetName("builtin_only_graph");
  graph->TopologicalSorting();
  gert::GeModelBuilder builder(graph);
  auto ge_root_model =
      builder
          .AddTaskDef("Add",
                      gert::AiCoreTaskDefFaker("add_stub").ArgsFormat("{i_instance0*}{i_instance1*}{o_instance0*}"))
          .FakeTbeBin({"Add"})
          .BuildGeRootModel();
  if ((ge_root_model == nullptr) || (!FinalizeRootModelForTest(ge_root_model, [](const OpDescPtr &) {}))) {
    return nullptr;
  }
  return ge_root_model;
}

GeRootModelPtr CreateMixedCustomOpRootModel() {
  auto graph = BuildMixedCustomOpGraph();
  gert::GeModelBuilder builder(graph);
  // Annotated 任务带 args_format（输出槽在前）；Callback 任务与真实前端一致不设 args_format
  auto ge_root_model =
      builder
          .AddTaskDef(
              "custom_annotated",
              gert::CustomTaskDefFaker("annotated_stub").ArgsFormat("{o_instance0*}{i_instance0*}{i_instance1*}"))
          .AddTaskDef("custom_callback", gert::CustomTaskDefFaker("callback_stub"))
          .FakeTbeBin({"custom_annotated", "custom_callback"})
          .BuildGeRootModel();
  if (ge_root_model == nullptr) {
    return nullptr;
  }
  if (!FinalizeRootModelForTest(ge_root_model, [](const OpDescPtr &op_desc) {
        const auto mode = (op_desc->GetType() == kAnnotatedOpType) ? CustomTaskArgsMode::kAnnotatedArgs
                                                                   : CustomTaskArgsMode::kUpdateCallback;
        ApplyCustomRouteAndMode(op_desc, mode);
      })) {
    return nullptr;
  }
  return ge_root_model;
}

constexpr char kAnnotatedLaunch0Kernel[] = "fake_annotated_launch0_kernel";
constexpr char kAnnotatedLaunch1Kernel[] = "fake_annotated_launch1_kernel__kernel0";

std::vector<std::string> AddAnnotatedMultiLaunchKernels(const GeModelPtr &ge_model) {
  const std::vector<char> launch0_bin{'l', 'a', 'u', 'n', 'c', 'h', '0'};
  const std::vector<char> launch1_bin{'l', 'a', 'u', 'n', 'c', 'h', '1'};
  ge_model->GetTBEKernelStore().AddKernel(
      std::make_shared<OpKernelBin>(kAnnotatedLaunch0Kernel, std::vector<char>(launch0_bin)));
  ge_model->GetTBEKernelStore().AddKernel(
      std::make_shared<OpKernelBin>(kAnnotatedLaunch1Kernel, std::vector<char>(launch1_bin)));
  if (!ge_model->GetTBEKernelStore().Build()) {
    return {};
  }
  for (const auto &node : ge_model->GetGraph()->GetDirectNode()) {
    const auto op_desc = node->GetOpDesc();
    if ((op_desc == nullptr) || (op_desc->GetType() != kAnnotatedOpType)) {
      continue;
    }
    const std::string launch_prefix0 = ATTR_NAME_CUSTOM_LAUNCH_PREFIX + "0_";
    const std::string launch_prefix1 = ATTR_NAME_CUSTOM_LAUNCH_PREFIX + "1_";
    (void)AttrUtils::SetListStr(op_desc, ATTR_NAME_KERNEL_NAMES_PREFIX, {launch_prefix0, launch_prefix1});
    (void)AttrUtils::SetStr(op_desc, launch_prefix0 + ATTR_NAME_TBE_KERNEL_NAME, kAnnotatedLaunch0Kernel);
    (void)AttrUtils::SetStr(op_desc, launch_prefix1 + ATTR_NAME_TBE_KERNEL_NAME, kAnnotatedLaunch1Kernel);
    break;
  }
  const std::string launch1_bin_str(launch1_bin.begin(), launch1_bin.end());
  const std::string launch1_file =
      "fake_annotated_launch1_kernel_" + std::to_string(std::hash<std::string>{}(launch1_bin_str)) + ".o";
  return {std::string(kAnnotatedLaunch0Kernel) + ".o", launch1_file};
}

std::string ExpectedKernelBinFileNameForType(const char *const op_type) {
  // FakeTbeBin 命名规则 "te_<optype>_12345_AicoreKernel"，归档文件名沿 GetKernelNameWithExtension 加 .o 后缀
  return std::string("te_") + op_type + "_12345_AicoreKernel.o";
}
}  // namespace

class Om2CustomOpSt : public testing::Test {
 public:
  void SetUp() override {
    const ::testing::TestInfo *test_info = ::testing::UnitTest::GetInstance()->current_test_info();
    test_work_dir = EnvPath().GetOrCreateCaseTmpPath(test_info->test_case_name());
    setenv("ASCEND_WORK_PATH", test_work_dir.c_str(), 1);
    setenv("ASCEND_HOME_PATH", EnvPath().GetAscendInstallPath().c_str(), 1);
    // 与用例内动态编译一致：-O0 加速 + LSAN 抑制（g++ 子进程）
    setenv("ASAN_OPTIONS", "detect_leaks=0:halt_on_error=0", 1);
    setenv("LSAN_OPTIONS", "exitcode=0", 1);
    fast_build_guard_ = std::make_unique<ScopedGraphOptions>(kFastOm2BuildOptions);
  }

  void TearDown() override {
    fast_build_guard_.reset();
    unsetenv("ASCEND_WORK_PATH");
    unsetenv("ASCEND_HOME_PATH");
    unsetenv("ASAN_OPTIONS");
    unsetenv("LSAN_OPTIONS");
  }

 protected:
  static void RegisterAnnotatedStubOp() {
    ASSERT_EQ(CustomOpFactory::RegisterCustomOpCreator(
                  AscendString(kAnnotatedOpType),
                  []() -> std::unique_ptr<BaseCustomOp> { return std::make_unique<TestAnnotatedCustomOp>(); }),
              GRAPH_SUCCESS);
  }

  static void RegisterCallbackStubOp() {
    ASSERT_EQ(CustomOpFactory::RegisterCustomOpCreator(
                  AscendString(kCallbackOpType),
                  []() -> std::unique_ptr<BaseCustomOp> { return std::make_unique<TestCallbackCustomOp>(); }),
              GRAPH_SUCCESS);
  }

  static void UnregisterStubOps() {
    CustomOpFactory::RemoveCustomOps({AscendString(kAnnotatedOpType), AscendString(kCallbackOpType)});
  }

  // 出包 + zip 内容统一校验：expected_entries 均存在、forbidden_entries 均不存在、
  // manifest 的 required_executor_version 为空（特性不登记口径）
  void SaveAndCheckOm2(const GeRootModelPtr &root, const std::string &file_name,
                       const std::vector<std::string> &expected_entries,
                       const std::vector<std::string> &forbidden_entries) {
    ASSERT_NE(root, nullptr);
    const std::string output_file = test_work_dir + "/" + file_name;
    ModelBufferData model_data;
    const auto ret = Om2PackageHelper().SaveToOmRootModel(root, output_file, model_data, false);
    ASSERT_EQ(ret, SUCCESS) << "SaveToOmRootModel failed for " << file_name;
    ASSERT_TRUE(mmAccess2(output_file.c_str(), M_F_OK) == EOK) << "om2 file missing: " << output_file;

    uint32_t model_buf_size = 0U;
    const auto model_buf = GetBinDataFromFile(output_file, model_buf_size);
    ASSERT_NE(model_buf, nullptr);
    ASSERT_GT(model_buf_size, 0U);
    gert::ZipArchiveReader archive(reinterpret_cast<const uint8_t *>(model_buf.get()), model_buf_size);
    ASSERT_TRUE(archive.IsGood());
    const auto file_names = archive.ListFiles();
    const auto contains = [&file_names](const std::string &pattern) {
      return std::any_of(file_names.begin(), file_names.end(),
                         [&pattern](const auto &name) { return name.find(pattern) != std::string::npos; });
    };
    for (const auto &entry : expected_entries) {
      EXPECT_TRUE(contains(entry)) << "om2 archive should contain: " << entry;
    }
    for (const auto &entry : forbidden_entries) {
      EXPECT_FALSE(contains(entry)) << "om2 archive must not contain: " << entry;
    }

    const auto manifest_it = std::find_if(file_names.begin(), file_names.end(), [](const auto &name) {
      return name.find("manifest.json") != std::string::npos;
    });
    ASSERT_NE(manifest_it, file_names.end()) << "om2 archive should contain manifest.json";
    size_t manifest_size = 0U;
    const auto manifest_buf = archive.ExtractToMem(*manifest_it, manifest_size);
    ASSERT_NE(manifest_buf, nullptr);
    const JsonFile manifest_json(reinterpret_cast<const uint8_t *>(manifest_buf.get()), manifest_size);
    ASSERT_TRUE(manifest_json.IsValid());
    JsonFile compat_json;
    ASSERT_TRUE(manifest_json.Get("compatibility", compat_json));
    std::string required_version;
    if (compat_json.Get("required_executor_version", required_version)) {
      EXPECT_TRUE(required_version.empty()) << "custom op models must not raise required_executor_version";
    }
  }

  std::string ReadOm2Source(const std::string &file_name, const std::string &pattern) {
    const std::string output_file = test_work_dir + "/" + file_name;
    uint32_t model_buf_size = 0U;
    const auto model_buf = GetBinDataFromFile(output_file, model_buf_size);
    if ((model_buf == nullptr) || (model_buf_size == 0U)) {
      return "";
    }
    gert::ZipArchiveReader archive(reinterpret_cast<const uint8_t *>(model_buf.get()), model_buf_size);
    if (!archive.IsGood()) {
      return "";
    }
    for (const auto &file_name_in_zip : archive.ListFiles()) {
      if (file_name_in_zip.find(pattern) != std::string::npos) {
        size_t source_size = 0U;
        const auto source = archive.ExtractToMem(file_name_in_zip, source_size);
        if ((source != nullptr) && (source_size > 0U)) {
          return std::string(reinterpret_cast<const char *>(source.get()), source_size);
        }
      }
    }
    return "";
  }

  std::string test_work_dir;
  std::unique_ptr<ScopedGraphOptions> fast_build_guard_;
};

// 纯声明式正向端到端：真实落盘 .om2（codegen + pbody 真实 g++ 编译 + zip 归档）。
// 校验：kernel bin(.o) 入包、pbody so 存在（生成码可编译性的直接证据）、不走 Portable 序列化链
TEST_F(Om2CustomOpSt, AnnotatedArgs_ShouldSaveOm2Successfully_WhenCustomOpDeclaresSlotsWithOutputFirst) {
  // slow_test_limit = 5000
  RegisterAnnotatedStubOp();
  // 槽序故意输出在前（与 example 的 DeclareLaunchArgs 声明一致），体现声明式槽序自由
  auto root = CreateSingleCustomOpRootModel(kAnnotatedOpType, CustomTaskArgsMode::kAnnotatedArgs,
                                            "{o_instance0*}{i_instance0*}{i_instance1*}");
  ASSERT_NE(root, nullptr);
  const auto &subgraph_models = root->GetSubgraphInstanceNameToModel();
  ASSERT_FALSE(subgraph_models.empty());
  const auto ge_model = subgraph_models.begin()->second;
  ASSERT_NE(ge_model, nullptr);
  const auto launch_files = AddAnnotatedMultiLaunchKernels(ge_model);
  ASSERT_EQ(launch_files.size(), 2U);
  std::vector<std::string> expected_entries = {ExpectedKernelBinFileNameForType(kAnnotatedOpType), "_om2.so"};
  expected_entries.insert(expected_entries.end(), launch_files.begin(), launch_files.end());
  SaveAndCheckOm2(root, "fake_test_annotated_custom_op.om2", expected_entries, {"CustomKernel.bin"});
  UnregisterStubOps();
}

// 声明式槽含高位为 1 的 uint64_t 立即数：生成代码必须使用无符号字面量，避免转 int64_t 后 narrowing 编译失败
TEST_F(Om2CustomOpSt, AnnotatedArgs_ShouldCompileUnsignedCustomValueSlots_WhenHighBitSet) {
  // slow_test_limit = 5000
  RegisterAnnotatedStubOp();
  auto root = CreateSingleCustomOpRootModel(
      kAnnotatedOpType, CustomTaskArgsMode::kAnnotatedArgs,
      "{i_instance0*}{i_instance1*}{o_instance0*}{#18446744073709551615}{#9223372036854775808}");
  ASSERT_NE(root, nullptr);
  const std::string file_name = "fake_test_annotated_unsigned_custom_values.om2";
  SaveAndCheckOm2(root, file_name, {ExpectedKernelBinFileNameForType(kAnnotatedOpType), "_om2.so"}, {});
  const std::string load_run = ReadOm2Source(file_name, "_load_and_run.cpp");
  ASSERT_FALSE(load_run.empty());
  EXPECT_NE(load_run.find(".custom_value = 18446744073709551615ULL"), std::string::npos);
  EXPECT_NE(load_run.find(".custom_value = 9223372036854775808ULL"), std::string::npos);
  UnregisterStubOps();
}

// 负向：声明式槽含变长自定义数据（CUSTOM_DATA_BLOCK）——OM2 出图路径无加载期 blob 上传能力，
// 构建期在参数格式解析阶段显式失败，不产出静默含未初始化槽的模型
TEST_F(Om2CustomOpSt, AnnotatedArgs_ShouldRejectBuildExplicitly_WhenArgsFormatContainsCustomDataBlock) {
  RegisterAnnotatedStubOp();
  auto root = CreateSingleCustomOpRootModel(kAnnotatedOpType, CustomTaskArgsMode::kAnnotatedArgs,
                                            "{o_instance0*}{i_instance0*}{i_instance1*}{custom_data_block0.16bytes}");
  ASSERT_NE(root, nullptr);
  const auto model = root->GetSubgraphInstanceNameToModel().begin()->second;
  gert::GertModelData data;
  const auto ret = Om2PackageHelper().BuildOm2ModelData(model, data, root);
  UnregisterStubOps();
  EXPECT_NE(ret, SUCCESS) << "CUSTOM_DATA_BLOCK slot must fail the build explicitly";
}

// 声明式槽含 workspace/占位/立即数：初值必须按声明槽序写入各自槽位，不能因 union 未填
// tensor.args_offset 而全部落到 slot 0 覆盖首个槽
TEST_F(Om2CustomOpSt, AnnotatedArgs_ShouldWriteInitialValueBySlotOrder_WhenSlotsContainNonTensor) {
  // slow_test_limit = 5000
  RegisterAnnotatedStubOp();
  auto root = CreateSingleCustomOpRootModel(kAnnotatedOpType, CustomTaskArgsMode::kAnnotatedArgs,
                                            "{i_instance0*}{i_instance1*}{ws0}{}{#5}{o_instance0*}");
  ASSERT_NE(root, nullptr);
  const auto &subgraph_models = root->GetSubgraphInstanceNameToModel();
  ASSERT_FALSE(subgraph_models.empty());
  const auto ge_model = subgraph_models.begin()->second;
  ASSERT_NE(ge_model, nullptr);
  ASSERT_NE(ge_model->GetGraph(), nullptr);
  for (const auto &node : ge_model->GetGraph()->GetDirectNode()) {
    const auto op_desc = node->GetOpDesc();
    if ((op_desc != nullptr) && (op_desc->GetType() == kAnnotatedOpType)) {
      op_desc->SetWorkspace({0});
      op_desc->SetWorkspaceBytes({64});
    }
  }
  const std::string file_name = "fake_test_annotated_non_tensor_slots.om2";
  SaveAndCheckOm2(root, file_name, {ExpectedKernelBinFileNameForType(kAnnotatedOpType), "_om2.so"}, {});
  const std::string load_run = ReadOm2Source(file_name, "_load_and_run.cpp");
  ASSERT_FALSE(load_run.empty());
  EXPECT_NE(load_run.find("static_cast<uint64_t>(j) * sizeof(uint64_t)"), std::string::npos);
  EXPECT_EQ(load_run.find("host_args + a.data.tensor.args_offset"), std::string::npos);
  UnregisterStubOps();
}

// 混合形态端到端：同模型内声明式+回调式共存 → codegen 生成双 dispatch 子函数与运行期策略分流
// wrapper（needs 同时置 eager/callback/annotated），两个 kernel bin 各自入包
TEST_F(Om2CustomOpSt, AnnotatedAndCallback_ShouldSaveOm2Successfully_WhenModelMixesBothCustomOpForms) {
  // slow_test_limit = 5000
  RegisterAnnotatedStubOp();
  RegisterCallbackStubOp();
  auto root = CreateMixedCustomOpRootModel();
  SaveAndCheckOm2(root, "fake_test_annotated_callback_mixed.om2",
                  {ExpectedKernelBinFileNameForType(kAnnotatedOpType),
                   ExpectedKernelBinFileNameForType(kCallbackOpType), "_om2.so"},
                  {"CustomKernel.bin"});
  UnregisterStubOps();
}

// 对照场景：纯内置 Aicore 模型（不含任何自定义算子），四场景矩阵的基线
TEST_F(Om2CustomOpSt, BuiltinKernel_ShouldSaveOm2Successfully_WhenModelHasNoCustomOp) {
  // slow_test_limit = 5000
  auto root = CreateBuiltinAicoreRootModel();
  SaveAndCheckOm2(root, "fake_test_builtin_only.om2", {"te_Add_12345_AicoreKernel.o", "_om2.so"}, {"custom_ops"});
}

// 回调式单算子：kUpdateCallback 策略 → reserved 私有参数段 + Callback dispatch 生成码，
// 真实 g++ 编译并落盘 om2（stub 不实现 PortableOp，依赖非 Portable 可打包行为）
TEST_F(Om2CustomOpSt, CallbackArgs_ShouldSaveOm2Successfully_WhenCustomOpUsesUpdateCallbackMode) {
  // slow_test_limit = 5000
  RegisterCallbackStubOp();
  auto root = CreateSingleCustomOpRootModel(kCallbackOpType, CustomTaskArgsMode::kUpdateCallback, "");
  SaveAndCheckOm2(root, "fake_test_callback_only.om2", {ExpectedKernelBinFileNameForType(kCallbackOpType), "_om2.so"},
                  {"CustomKernel.bin"});
  UnregisterStubOps();
}

// None 策略单算子：走 eager 下发分支（不申报 args 刷新），验证 ResolveArgsRefreshStrategy 的 None 分支与打包链路
TEST_F(Om2CustomOpSt, NoneArgs_ShouldSaveOm2Successfully_WhenCustomOpUsesNoneMode) {
  // slow_test_limit = 5000
  RegisterCallbackStubOp();
  auto root = CreateSingleCustomOpRootModel(kCallbackOpType, CustomTaskArgsMode::kNone, "");
  SaveAndCheckOm2(root, "fake_test_none_only.om2", {ExpectedKernelBinFileNameForType(kCallbackOpType), "_om2.so"},
                  {"CustomKernel.bin"});
  UnregisterStubOps();
}
