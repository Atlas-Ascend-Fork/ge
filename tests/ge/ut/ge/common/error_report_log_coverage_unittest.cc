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

#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "common/om2/codegen/ast/ast_build_context.h"
#include "common/om2/codegen/ast/ast_context.h"
#include "common/om2/codegen/om2_codegen_types.h"
#include "common/om2/codegen/task_code_builder/rts/stream_switch_task_code_builder.h"
#include "common/om2/codegen/task_code_builder/task_code_builder_util.h"
#include "graph/compute_graph.h"
#include "graph/debug/ge_attr_define.h"
#include "graph/utils/graph_utils.h"
#include "graph/ge_tensor.h"
#include "graph/op_desc.h"
#include "graph/utils/attr_utils.h"

namespace ge {
namespace {
GeTensorDesc MakeTensorDesc(const std::vector<int64_t> &dims, const DataType data_type) {
  return GeTensorDesc(GeShape(dims), FORMAT_ND, data_type);
}

OpDescPtr MakeOpDesc(const GeTensorDesc &input_desc, const GeTensorDesc &output_desc) {
  auto op_desc = std::make_shared<OpDesc>("log_coverage_op", "LogCoverage");
  (void)op_desc->AddInputDesc(input_desc);
  (void)op_desc->AddOutputDesc(output_desc);
  return op_desc;
}

OpDescPtr MakeStreamSwitchOpDesc() {
  const GeTensorDesc tensor_desc = MakeTensorDesc({2U}, DT_FLOAT);
  auto op_desc = std::make_shared<OpDesc>("stream_switch_op", "StreamSwitch");
  (void)op_desc->AddInputDesc(tensor_desc);
  (void)op_desc->AddInputDesc(tensor_desc);
  (void)op_desc->SetInputOffset({0, 16});
  (void)AttrUtils::SetInt(op_desc, ATTR_NAME_STREAM_SWITCH_COND, static_cast<int64_t>(1));
  (void)AttrUtils::SetListInt(op_desc, ATTR_NAME_ACTIVE_STREAM_LIST, std::vector<int64_t>{0});
  return op_desc;
}
}  // namespace

TEST(OpDescVerifyLogCoverageTest, InputDescNotEqualReturnsFalse) {
  const GeTensorDesc output_desc = MakeTensorDesc({2U}, DT_FLOAT);
  const OpDescPtr lhs = MakeOpDesc(MakeTensorDesc({1U, 2U}, DT_FLOAT), output_desc);
  const OpDescPtr rhs = MakeOpDesc(MakeTensorDesc({1U, 3U}, DT_FLOAT), output_desc);
  EXPECT_FALSE(*lhs == *rhs);
}

TEST(OpDescVerifyLogCoverageTest, OutputDescNotEqualReturnsFalse) {
  const GeTensorDesc input_desc = MakeTensorDesc({1U, 2U}, DT_FLOAT);
  const OpDescPtr lhs = MakeOpDesc(input_desc, MakeTensorDesc({2U}, DT_FLOAT));
  const OpDescPtr rhs = MakeOpDesc(input_desc, MakeTensorDesc({2U}, DT_INT32));
  EXPECT_FALSE(*lhs == *rhs);
}

TEST(OpDescVerifyLogCoverageTest, DescsEqualReturnsTrue) {
  const GeTensorDesc tensor_desc = MakeTensorDesc({1U, 2U}, DT_FLOAT);
  const OpDescPtr lhs = MakeOpDesc(tensor_desc, tensor_desc);
  const OpDescPtr rhs = MakeOpDesc(tensor_desc, tensor_desc);
  EXPECT_TRUE(*lhs == *rhs);
}

class StreamSwitchAttrLogCoverageTest : public testing::Test {
 protected:
  void SetUp() override {
    builder_ = std::make_unique<StreamSwitchTaskCodeBuilder>(ast_);
  }

  void TearDown() override {}

  TaskSemanticContributeContext MakeContributeContext(const domi::TaskDef &task_def, const OpDescPtr &op_desc) {
    runtime_.stream_num = 2U;
    var_addr_ranges_[0U] = VarAddrInfo{16U, 0U, "var0"};
    var_addr_ranges_[16U] = VarAddrInfo{16U, 1U, "var1"};
    return TaskSemanticContributeContext{ModelTaskType::MODEL_TASK_STREAM_SWITCH,
                                         task_def,
                                         0,
                                         op_desc,
                                         &runtime_,
                                         &model_io_,
                                         nullptr,
                                         &weight_offset_to_varname_,
                                         &fileconst_output_offset_to_varname_,
                                         &var_addr_ranges_,
                                         &op_id_to_input_edges_,
                                         nullptr,
                                         &next_args_table_index_,
                                         &next_host_args_offset_,
                                         nullptr,
                                         nullptr,
                                         0U};
  }

  AstContext ctx_;
  AstBuildContext ast_{ctx_};
  std::unique_ptr<StreamSwitchTaskCodeBuilder> builder_;
  RuntimeResourceSemantic runtime_;
  ModelIoSemantic model_io_;
  std::unordered_map<int64_t, std::string> weight_offset_to_varname_;
  std::unordered_map<int64_t, std::string> fileconst_output_offset_to_varname_;
  VarAddrRangeMap var_addr_ranges_;
  std::unordered_map<int64_t, OpInputEdges> op_id_to_input_edges_;
  uint64_t next_args_table_index_ = 0U;
  uint64_t next_host_args_offset_ = 0U;
};

TEST_F(StreamSwitchAttrLogCoverageTest, DescribeAttrValueCoversAllTypes) {
  const OpDescPtr op_desc = MakeStreamSwitchOpDesc();
  EXPECT_EQ(DescribeAttrValue(op_desc, ATTR_NAME_SWITCH_DATA_TYPE), "a list or an unsupported type");

  (void)AttrUtils::SetStr(op_desc, ATTR_NAME_SWITCH_DATA_TYPE, "float16");
  EXPECT_EQ(DescribeAttrValue(op_desc, ATTR_NAME_SWITCH_DATA_TYPE), "a string (float16)");

  (void)AttrUtils::SetFloat(op_desc, ATTR_NAME_SWITCH_DATA_TYPE, 1.5F);
  EXPECT_EQ(DescribeAttrValue(op_desc, ATTR_NAME_SWITCH_DATA_TYPE), "a float (1.500000)");

  (void)AttrUtils::SetBool(op_desc, ATTR_NAME_SWITCH_DATA_TYPE, true);
  EXPECT_EQ(DescribeAttrValue(op_desc, ATTR_NAME_SWITCH_DATA_TYPE), "a bool (true)");

  (void)AttrUtils::SetBool(op_desc, ATTR_NAME_SWITCH_DATA_TYPE, false);
  EXPECT_EQ(DescribeAttrValue(op_desc, ATTR_NAME_SWITCH_DATA_TYPE), "a bool (false)");

  (void)AttrUtils::SetListInt(op_desc, ATTR_NAME_SWITCH_DATA_TYPE, std::vector<int64_t>{1, 2});
  EXPECT_EQ(DescribeAttrValue(op_desc, ATTR_NAME_SWITCH_DATA_TYPE), "a list or an unsupported type");
}

TEST_F(StreamSwitchAttrLogCoverageTest, ContributeDataTypeNotIntReturnsFailed) {
  const domi::TaskDef task_def;
  const OpDescPtr op_desc = MakeStreamSwitchOpDesc();
  (void)AttrUtils::SetStr(op_desc, ATTR_NAME_SWITCH_DATA_TYPE, "float16");
  auto context = MakeContributeContext(task_def, op_desc);
  EXPECT_NE(builder_->Contribute(context), SUCCESS);
}

TEST(GraphUtilsRemoveNodesLogCoverageTest, NullNodeInOrderedListReturnsFailed) {
  const ComputeGraphPtr graph = std::make_shared<ComputeGraph>("remove_nodes_log_coverage_graph");
  (void)graph->AddNode(std::make_shared<OpDesc>("data", "Data"));
  const std::vector<NodePtr> ordered_nodes{nullptr};
  EXPECT_EQ(GraphUtils::IsolateAndRemoveNodesWithoutRelink(graph, ordered_nodes), GRAPH_FAILED);
}

TEST_F(StreamSwitchAttrLogCoverageTest, ContributeDataTypeIntSucceeds) {
  const domi::TaskDef task_def;
  const OpDescPtr op_desc = MakeStreamSwitchOpDesc();
  (void)AttrUtils::SetInt(op_desc, ATTR_NAME_SWITCH_DATA_TYPE, static_cast<int64_t>(0));
  auto context = MakeContributeContext(task_def, op_desc);
  EXPECT_EQ(builder_->Contribute(context), SUCCESS);
}
}  // namespace ge
