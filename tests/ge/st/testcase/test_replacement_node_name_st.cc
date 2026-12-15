/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */
#include <gtest/gtest.h>
#include <atomic>
#include <map>
#include <string>
#include <unistd.h>

#include "ge_graph_dsl/graph_dsl.h"
#include "ge_graph_dsl/assert/graph_assert.h"
#include "ge/ge_api.h"
#include "graph/utils/graph_utils.h"
#include "graph/utils/graph_utils_ex.h"
#include "graph/utils/node_adapter.h"
#include "graph/fast_graph/execute_graph.h"
#include "graph/op_desc.h"
#include "graph/graph.h"
#include "graph/operator.h"
#include "graph/ge_local_context.h"
#include "ge_running_env/ge_running_env_faker.h"
#include "ge_running_env/fake_op.h"
#include "ge_running_env/fake_graph_optimizer.h"
#include "ge_running_env/fake_ops_kernel_builder.h"
#include "ge_running_env/op_reg.h"
#include "utils/mock_ops_kernel_builder.h"
#include "utils/taskdef_builder.h"
#include "register/register_custom_pass.h"
#include "register/pass_option_utils.h"
#include "register/op_tiling_registry.h"
#include "faker/space_registry_faker.h"
#include "ge/fusion/pass/pattern_fusion_pass.h"
#include "ge/fusion/pass/fusion_pass_reg.h"
#include "es_ge_test_ops.h"
#include "common/opskernel/ops_kernel_info_types.h"

#define private public
#include "compiler/graph/fusion/pass/pass_registry.h"
#undef private

namespace ge {
namespace fusion {
namespace {

static std::atomic<int> g_pass_run_count{0};

// 融合 Pass 注册表是全局单例：进入作用域时保存注册表，退出时恢复，
// 使用例内注册的 Pass 不留给同进程的其他用例，也不影响其他用例已注册的 Pass
class PassRegistryGuard {
 public:
  PassRegistryGuard() {
    const auto &registry = PassRegistry::GetInstance();
    name_2_fusion_pass_regs_ = registry.name_2_fusion_pass_regs_;
    pass_name_to_origins_ = registry.pass_name_to_origins_;
    descriptor_key_2_python_pass_descs_ = registry.descriptor_key_2_python_pass_descs_;
    pass_name_2_python_pass_create_contexts_ = registry.pass_name_2_python_pass_create_contexts_;
  }
  ~PassRegistryGuard() {
    auto &registry = PassRegistry::GetInstance();
    registry.name_2_fusion_pass_regs_ = std::move(name_2_fusion_pass_regs_);
    registry.pass_name_to_origins_ = std::move(pass_name_to_origins_);
    registry.descriptor_key_2_python_pass_descs_ = std::move(descriptor_key_2_python_pass_descs_);
    registry.pass_name_2_python_pass_create_contexts_ = std::move(pass_name_2_python_pass_create_contexts_);
  }
  PassRegistryGuard(const PassRegistryGuard &) = delete;
  PassRegistryGuard &operator=(const PassRegistryGuard &) = delete;

 private:
  std::map<std::string, FusionPassRegistrationData> name_2_fusion_pass_regs_;
  std::map<std::string, FusionPassOrigin> pass_name_to_origins_;
  std::map<std::string, PythonPassDescriptor> descriptor_key_2_python_pass_descs_;
  std::map<std::string, PythonPassCreateContext> pass_name_2_python_pass_create_contexts_;
};

graphStatus StubInferShape(Operator &op) {
  auto op_desc = OpDescUtils::GetOpDescFromOperator(op);
  if (op_desc->GetInputsSize() > 0U && op_desc->GetOutputsSize() > 0U) {
    *op_desc->MutableOutputDesc(0) = *op_desc->GetInputDescPtr(0);
  }
  return GRAPH_SUCCESS;
}

void MockGenerateTask() {
  auto aicore_func = [](const ge::Node &node, RunContext &context, std::vector<domi::TaskDef> &tasks) -> Status {
    auto op_desc = node.GetOpDesc();
    op_desc->SetOpKernelLibName("AiCoreLib");
    size_t arg_size = 100U;
    std::vector<uint8_t> args(arg_size, 0);
    domi::TaskDef task_def;
    task_def.set_type(static_cast<uint32_t>(ModelTaskType::MODEL_TASK_KERNEL));
    auto kernel_info = task_def.mutable_kernel();
    kernel_info->set_args(args.data(), args.size());
    kernel_info->set_args_size(arg_size);
    kernel_info->mutable_context()->set_kernel_type(static_cast<uint32_t>(ccKernelType::TE));
    kernel_info->set_kernel_name(node.GetName());
    kernel_info->set_block_dim(1);
    uint16_t args_offset[2] = {0};
    kernel_info->mutable_context()->set_args_offset(args_offset, 2 * sizeof(uint16_t));
    kernel_info->mutable_context()->set_op_index(node.GetOpDesc()->GetId());
    tasks.emplace_back(task_def);
    return SUCCESS;
  };
  MockForGenerateTask("AiCoreLib", aicore_func);
  MockForGenerateTask("AIcoreEngine", aicore_func);
}

// TransData → Relu，Replacement 内经 GNode::SetName 指定融合产物名
class TransDataRenamePass : public PatternFusionPassV2 {
 protected:
  std::vector<PatternUniqPtr> Patterns() override {
    std::vector<PatternUniqPtr> patterns;
    auto pattern_graph = ge::es::EsGraphBuilder("pattern");
    auto esb_graph = pattern_graph.GetCGraphBuilder();
    auto data = EsCreateGraphInput(esb_graph, 0);
    auto transdata = EsTransData(data, "0", "29", 0, 0, 0);
    esb_graph->SetGraphOutput(transdata, 0);
    patterns.emplace_back(std::make_unique<Pattern>(std::move(*pattern_graph.BuildAndReset())));
    return patterns;
  }
  bool MeetRequirements(const std::unique_ptr<MatchResult> &match_result, CustomPassContext &pass_context) override {
    return true;
  }
  GraphUniqPtr Replacement(const std::unique_ptr<MatchResult> &match_result, CustomPassContext &pass_context) override {
    ++g_pass_run_count;
    auto replace_graph = ge::es::EsGraphBuilder("replacement");
    auto esb_graph = replace_graph.GetCGraphBuilder();
    auto data = EsCreateGraphInput(esb_graph, 0);
    auto relu = EsRelu(data);
    esb_graph->SetGraphOutput(relu, 0);
    // 构图后经 ES tensor holder 的 GNode 直接指定融合产物名（GNode::SetName 全链）
    (void)relu->GetProducer().SetName(ge::AscendString("MyFusedRelu"));
    return replace_graph.BuildAndReset();
  }
};

void InstallFusionEnv() {
  auto ge_env = GeRunningEnvFaker();
  ge_env.Reset()
      .Install(FakeEngine("DNN_VM_GE_LOCAL").KernelInfoStore("DNN_VM_GE_LOCAL_OP_STORE"))
      .Install(FakeEngine("AIcoreEngine").KernelInfoStore("AiCoreLib").GraphOptimizer("AIcoreEngine"))
      .Install(FakeOp(DATA).InfoStoreAndBuilder("DNN_VM_GE_LOCAL_OP_STORE").InferShape(StubInferShape))
      .Install(FakeOp(NETOUTPUT).InfoStoreAndBuilder("DNN_VM_GE_LOCAL_OP_STORE").InferShape(StubInferShape))
      .Install(FakeOp(CONSTANT).InfoStoreAndBuilder("DNN_VM_GE_LOCAL_OP_STORE").InferShape(StubInferShape))
      .Install(FakeOp(IDENTITY).InfoStoreAndBuilder("DNN_VM_GE_LOCAL_OP_STORE").InferShape(StubInferShape))
      .Install(FakeOp(TRANSDATA).InfoStoreAndBuilder("AiCoreLib").InferShape(StubInferShape))
      .Install(FakeOp(RELU).InfoStoreAndBuilder("AiCoreLib").InferShape(StubInferShape));
  optiling::OpTilingFuncV2 tilingfun = [](const ge::Operator &op, const optiling::OpCompileInfoV2 &compile_info,
                                          optiling::OpRunInfoV2 &run_info) -> bool {
    run_info.SetWorkspaces({1024});
    return true;
  };
  optiling::OpTilingRegistryInterf_V2(TRANSDATA, tilingfun);
  REGISTER_OP_TILING_UNIQ_V2(TransData, tilingfun, 1);
  optiling::OpTilingRegistryInterf_V2(RELU, tilingfun);
  REGISTER_OP_TILING_UNIQ_V2(Relu, tilingfun, 1);

  // 替换引入的 Relu 节点参与 shape/datatype 推导，补注册 gert infer_shape/infer_datatype
  gert::SpaceRegistryFaker::CreateDefaultSpaceRegistryImpl2(true);
  auto space_registry = gert::DefaultOpImplSpaceRegistryV2::GetInstance().GetSpaceRegistry();
  auto relu_impl = (space_registry != nullptr) ? space_registry->CreateOrGetOpImpl("Relu") : nullptr;
  if (relu_impl != nullptr) {
    relu_impl->infer_shape = [](gert::InferShapeContext *context) -> graphStatus {
      const auto input_shape = context->GetInputShape(0U);
      auto output_shape = context->GetOutputShape(0U);
      output_shape->SetDimNum(input_shape->GetDimNum());
      for (size_t dim = 0U; dim < input_shape->GetDimNum(); ++dim) {
        output_shape->AppendDim(input_shape->GetDim(dim));
      }
      return GRAPH_SUCCESS;
    };
    relu_impl->infer_datatype = [](gert::InferDataTypeContext *context) -> graphStatus {
      return context->SetOutputDataType(0, context->GetInputDataType(0U));
    };
  }
}

Graph BuildSimpleTransDataGraph() {
  auto data_cfg = OP_CFG(DATA).TensorDesc(FORMAT_NCHW, DT_FLOAT, {1, 16, 16, 16}).Attr(ATTR_NAME_INDEX, 0);
  auto transdata_cfg = OP_CFG(TRANSDATA).TensorDesc(FORMAT_NCHW, DT_FLOAT, {1, 16, 16, 16});
  auto netoutput_cfg = OP_CFG(NETOUTPUT).TensorDesc(FORMAT_NCHW, DT_FLOAT, {1, 16, 16, 16});
  DEF_GRAPH(g1) {
    CHAIN(NODE("data_1", data_cfg)
              ->EDGE(0, 0)
              ->NODE("transdata_1", transdata_cfg)
              ->EDGE(0, 0)
              ->NODE(NODE_NAME_NET_OUTPUT, netoutput_cfg));
  };
  return ToGeGraph(g1);
}
}  // namespace

class ReplacementNodeNameTest : public testing::Test {
 protected:
  void SetUp() override {
    g_pass_run_count = 0;
    MockGenerateTask();
  }
  void TearDown() override {
    // 用例内注册的融合 pass 已随 PassRegistryGuard 恢复，不留给同进程的其他用例
    EXPECT_EQ(PassRegistry::GetInstance().name_2_fusion_pass_regs_.count("TransDataRenamePass"), 0U);
    OpsKernelBuilderRegistry::GetInstance().Unregister("AiCoreLib");
    OpsKernelBuilderRegistry::GetInstance().Unregister("DNN_VM_GE_LOCAL_OP_STORE");
    ResetOoTable();
  }
  void ResetOoTable() {
    GetThreadLocalContext().GetOo().Initialize({}, OptionRegistry::GetInstance().GetRegisteredOptTable());
    GetThreadLocalContext().SetGlobalOption({});
    GetThreadLocalContext().SetSessionOption({});
    GetThreadLocalContext().SetGraphOption({});
  }
};

/**
 * 用例描述：V2 融合 pass 在 Replacement 内经 GNode::SetName 指定融合产物名，入图时参考
 *           SuperKernel 拼接规则拼接被替换子图拓扑首尾节点名后缀（基名_start_<首>_end_<尾>）；
 *           被替换子图为单节点 transdata_1，首尾同名，后缀为 _start_transdata_1_end_transdata_1
 * 预置条件：
 *   1. Fake AIcoreEngine引擎及 Data/TransData/Relu/NetOutput 算子的 InfoStore 和 Builder
 *   2. Mock GenerateTask 桩住算子编译的 Task 生成
 *   3. 注册 TransDataRenamePass（TransData → Relu，Replacement 内 SetName("MyFusedRelu")）；
 *      注册表在用例结束时恢复到注册前的状态，注册项不留给同进程的其他用例
 * 测试步骤：
 *   1. 构造 Data→TransData→NetOutput 图
 *   2. 创建 Session，AddGraph，BuildGraph 触发编译流程
 * 测试步骤后的预期结果：
 *   1. BuildGraph 返回 SUCCESS，pass 执行了 Replacement
 *   2. 编译后图中存在名为 MyFusedRelu_start_transdata_1_end_transdata_1 的 Relu 节点
 *      （自定义名作为基名 + 被替换子图首尾节点名后缀，携带边界溯源信息）
 *   3. 图中不存在裸名 MyFusedRelu（基名必然拼接后缀入图）
 */
TEST_F(ReplacementNodeNameTest, SetNameKeptAfterBuildGraph) {
  InstallFusionEnv();
  // 作用域结束时恢复融合 Pass 注册表
  PassRegistryGuard pass_registry_guard;
  REG_FUSION_PASS(TransDataRenamePass).Stage(CustomPassStage::kBeforeInferShape);

  auto graph = BuildSimpleTransDataGraph();
  auto compute_graph = GraphUtilsEx::GetComputeGraph(graph);
  auto transdata_node = compute_graph->FindNode("transdata_1");
  ASSERT_NE(transdata_node, nullptr);
  transdata_node->GetOpDesc()->SetOpEngineName("AIcoreEngine");

  ResetOoTable();

  map<AscendString, AscendString> options;
  Session session(options);
  ASSERT_EQ(session.AddGraph(1, graph, options), SUCCESS);

  std::vector<InputTensorInfo> inputs;
  // 编译发生在 session 内部图上（原图对象不回写），经 DSL 阶段断言钩子在替换后的编译图上验证产物名。
  // 订阅替换发生后的早期阶段（后续编译阶段会继续变换图，晚期阶段无该节点名）
  DUMP_GRAPH_WHEN("RunCustomPassBeforeInfershape");

  ASSERT_EQ(session.BuildGraph(1, inputs), SUCCESS);
  EXPECT_EQ(g_pass_run_count.load(), 1);

  bool fused_name_kept = false;
  bool has_bare_name = false;
  std::string node_names;
  CHECK_GRAPH(RunCustomPassBeforeInfershape) {
    for (const auto &node : graph->GetDirectNode()) {
      node_names += node->GetName() + ", ";
      fused_name_kept = fused_name_kept || (node->GetName() == "MyFusedRelu_start_transdata_1_end_transdata_1");
      has_bare_name = has_bare_name || (node->GetName() == "MyFusedRelu");
    }
  };
  EXPECT_TRUE(fused_name_kept) << "actual nodes: " << node_names;
  EXPECT_FALSE(has_bare_name);
}

/**
 * 用例描述：GNode::SetName 的分支覆盖——null impl 失败分支、弱引用失效失败分支、FastNode 的 OpDesc 改名路径
 * 预置条件：无（纯节点对象操作，不依赖编译环境）
 * 测试步骤：
 *   1. 默认构造的 GNode（impl 为空）调 SetName，期望 GRAPH_FAILED
 *   2. 作用域内构图取 GNode，作用域外节点失效后调 SetName，期望失败
 *   3. ExecuteGraph 上构造 FastNode 经 ExecuteNode2GNode 转 GNode 后 SetName，期望成功且名字生效
 * 预期结果：三条分支行为与设计一致
 */
TEST_F(ReplacementNodeNameTest, GNodeSetNameBranches) {
  InstallFusionEnv();
  // null impl 失败分支（默认构造 impl 非空，显式置空）
  GNode gnode_null;
  gnode_null.impl_ = nullptr;
  EXPECT_EQ(gnode_null.SetName(ge::AscendString("x")), ge::GRAPH_FAILED);

  // 弱引用失效（节点析构后）失败分支
  GNode gnode_stale;
  {
    const auto op = std::make_shared<OpDesc>("stale", "PlainOp");
    const ComputeGraphPtr graph = std::make_shared<ComputeGraph>("stale_graph");
    const NodePtr node = graph->AddNode(op);
    gnode_stale = NodeAdapter::Node2GNode(node);
  }
  EXPECT_NE(gnode_stale.SetName(ge::AscendString("x")), ge::GRAPH_SUCCESS);

  // FastNode（无 compute_node）经 OpDesc 路径改名
  const auto native_graph = std::make_shared<ExecuteGraph>("owner");
  auto *fast_node = native_graph->AddNode(std::make_shared<OpDesc>("enode", "PlainOp"));
  ASSERT_NE(fast_node, nullptr);
  const auto gnode_fast = NodeAdapter::ExecuteNode2GNode(fast_node);
  ASSERT_NE(gnode_fast, nullptr);
  EXPECT_EQ(gnode_fast->SetName(ge::AscendString("fast_name")), ge::GRAPH_SUCCESS);
  ge::AscendString fast_name;
  EXPECT_EQ(gnode_fast->GetName(fast_name), ge::GRAPH_SUCCESS);
  EXPECT_EQ(fast_name, ge::AscendString("fast_name"));
}

/**
 * 用例描述：GNode::SetName 改名后，Graph 内按算子名的索引保持一致
 * 预置条件：InstallFusionEnv 安装的 Fake 引擎环境（SetUp 中的 MockGenerateTask 依赖该环境回收 mock 对象）
 * 测试步骤：
 *   1. Graph::AddNodeByOp 添加算子 old，经 GNode::SetName 改名为 new
 *   2. 用 FindNodeByName、FindOpByName 分别按新名、旧名、不存在的名字查询
 *   3. 再次用 AddOp 登记名为 old 的算子，并按新旧名分别 FindOpByName；重复 AddOp 同名算子
 * 测试步骤后的预期结果：
 *   1. 按新名：FindNodeByName 与 FindOpByName 均成功
 *   2. 按旧名及不存在的名字：FindOpByName 返回 GRAPH_FAILED
 *   3. 重新登记后按 old、new 查询均成功；重复登记同名算子返回 SUCCESS，且不改变查询结果
 */
TEST_F(ReplacementNodeNameTest, GNodeSetNameOpNameIndexSynced) {
  InstallFusionEnv();
  ge::Graph graph("op_index_graph");
  ge::Operator op("old", "PlainOp");
  GNode gnode = graph.AddNodeByOp(op);
  ASSERT_EQ(gnode.SetName(ge::AscendString("new")), ge::GRAPH_SUCCESS);

  ASSERT_NE(graph.FindNodeByName(ge::AscendString("new")), nullptr);
  ge::Operator found_op;
  ASSERT_EQ(graph.FindOpByName(std::string("new"), found_op), ge::GRAPH_SUCCESS);
  ge::AscendString found_name;
  (void)found_op.GetName(found_name);
  ASSERT_EQ(found_name, ge::AscendString("new"));
  ASSERT_EQ(graph.FindOpByName(std::string("old"), found_op), ge::GRAPH_FAILED);
  ASSERT_EQ(graph.FindOpByName(std::string("not_exist"), found_op), ge::GRAPH_FAILED);

  // 旧名释放后可重新登记，被改名的算子仍按新名可查
  ge::Operator op_old("old", "PlainOp");
  ASSERT_EQ(graph.AddOp(op_old), ge::GRAPH_SUCCESS);
  ASSERT_EQ(graph.FindOpByName(std::string("old"), found_op), ge::GRAPH_SUCCESS);
  ASSERT_EQ(graph.FindOpByName(std::string("new"), found_op), ge::GRAPH_SUCCESS);

  // 重复登记同名算子不覆盖已有算子
  ge::Operator op_dup("old", "PlainOp");
  ASSERT_EQ(graph.AddOp(op_dup), ge::GRAPH_SUCCESS);
  ASSERT_EQ(graph.FindOpByName(std::string("old"), found_op), ge::GRAPH_SUCCESS);
}
}  // namespace fusion
}  // namespace ge
