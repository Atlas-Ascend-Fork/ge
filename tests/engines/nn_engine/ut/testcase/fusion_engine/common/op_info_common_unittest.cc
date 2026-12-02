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
#include <nlohmann/json.hpp>
#include <iostream>
#include <string>
#include <vector>

#define protected public
#define private public
#include "common/fe_op_info_common.h"
#include "common/op_info_common.h"
#include "common/op_tensor_utils.h"
#include "common/graph_tuner_errorcode.h"
#include "common/platform_utils.h"
#include "common/configuration.h"
#include "compute_graph.h"
#include "graph/node.h"
#include "graph/op_desc.h"
#undef protected
#undef private

using namespace std;
using namespace fe;
using namespace ge;

class UTEST_op_info_common_unittest : public testing::Test {
 protected:
  void SetUp() {}

  void TearDown() {}

  static void CreateGraph(ComputeGraphPtr graph) {
    OpDescPtr bn_op = std::make_shared<OpDesc>("batchnormal", "BN");
    OpDescPtr relu_op = std::make_shared<OpDesc>("relu", "Cast");
    OpDescPtr out_op = std::make_shared<OpDesc>("out", "NetOutput");

    // add descriptor
    vector<int64_t> dims = {1, 2, 3, 4};
    GeShape shape(dims);

    GeTensorDesc in_desc1(shape);
    in_desc1.SetFormat(FORMAT_FRACTAL_NZ);
    in_desc1.SetDataType(DT_FLOAT16);
    bn_op->AddInputDesc("x", in_desc1);

    GeTensorDesc out_desc1(shape);
    out_desc1.SetFormat(FORMAT_FRACTAL_NZ);
    out_desc1.SetDataType(DT_FLOAT16);
    bn_op->AddOutputDesc("y", out_desc1);

    GeTensorDesc in_desc2(shape);
    in_desc2.SetFormat(FORMAT_FRACTAL_NZ);
    in_desc2.SetDataType(DT_FLOAT16);
    relu_op->AddInputDesc("x", in_desc2);

    GeTensorDesc out_desc2(shape);
    out_desc2.SetFormat(FORMAT_FRACTAL_NZ);
    out_desc2.SetDataType(DT_FLOAT16);
    relu_op->AddOutputDesc("y", out_desc2);

    GeTensorDesc in_desc3(shape);
    in_desc3.SetFormat(FORMAT_FRACTAL_NZ);
    in_desc3.SetDataType(DT_FLOAT16);
    out_op->AddInputDesc("x", in_desc3);

    GeTensorDesc out_desc3(shape);
    out_desc3.SetFormat(FORMAT_FRACTAL_NZ);
    out_desc3.SetDataType(DT_FLOAT16);
    out_op->AddOutputDesc("y", out_desc3);

    ge::AttrUtils::SetInt(bn_op, FE_IMPLY_TYPE, static_cast<int>(EN_IMPL_HW_TBE));
    ge::AttrUtils::SetInt(relu_op, FE_IMPLY_TYPE, static_cast<int>(EN_IMPL_HW_TBE));

    NodePtr bn_node = graph->AddNode(bn_op);
    NodePtr relu_node = graph->AddNode(relu_op);
    NodePtr out_node = graph->AddNode(out_op);

    GraphUtils::AddEdge(bn_node->GetOutDataAnchor(0), relu_node->GetInDataAnchor(0));
    GraphUtils::AddEdge(relu_node->GetOutDataAnchor(0), out_node->GetInDataAnchor(0));
  }
};

TEST_F(UTEST_op_info_common_unittest, check_weight_type_sub_data_null_pre_anchor) {
  ComputeGraphPtr sub_graph = std::make_shared<ComputeGraph>("sub_graph");
  ASSERT_NE(sub_graph, nullptr);
  OpDescPtr parent_op = std::make_shared<OpDesc>("parent", "PartitionedCall");
  parent_op->AddInputDesc("x", GeTensorDesc(GeShape({1}), FORMAT_ND, DT_FLOAT));
  parent_op->AddOutputDesc("y", GeTensorDesc(GeShape({1}), FORMAT_ND, DT_FLOAT));
  NodePtr parent_node = sub_graph->AddNode(parent_op);
  sub_graph->SetParentNode(parent_node);

  OpDescPtr data_op = std::make_shared<OpDesc>("sub_data", "Data");
  data_op->AddInputDesc("x", GeTensorDesc(GeShape({1}), FORMAT_ND, DT_FLOAT));
  data_op->AddOutputDesc("y", GeTensorDesc(GeShape({1}), FORMAT_ND, DT_FLOAT));
  (void)ge::AttrUtils::SetInt(data_op, ge::ATTR_NAME_PARENT_NODE_INDEX, static_cast<uint32_t>(0));
  NodePtr data_node = sub_graph->AddNode(data_op);
  ASSERT_NE(data_node, nullptr);

  uint32_t recursion_count = 0;
  EXPECT_FALSE(CheckWeightTypeQualifiedWithCount(data_node, "Const", recursion_count));
}

TEST_F(UTEST_op_info_common_unittest, check_weight_type_sub_data_qualified_parent) {
  ComputeGraphPtr sub_graph = std::make_shared<ComputeGraph>("sub_graph");
  ASSERT_NE(sub_graph, nullptr);
  OpDescPtr parent_op = std::make_shared<OpDesc>("parent", "PartitionedCall");
  parent_op->AddInputDesc("x", GeTensorDesc(GeShape({1}), FORMAT_ND, DT_FLOAT));
  parent_op->AddOutputDesc("y", GeTensorDesc(GeShape({1}), FORMAT_ND, DT_FLOAT));
  NodePtr parent_node = sub_graph->AddNode(parent_op);
  sub_graph->SetParentNode(parent_node);

  OpDescPtr const_op = std::make_shared<OpDesc>("parent_const", "Const");
  const_op->AddInputDesc("x", GeTensorDesc(GeShape({1}), FORMAT_ND, DT_FLOAT));
  const_op->AddOutputDesc("y", GeTensorDesc(GeShape({1}), FORMAT_ND, DT_FLOAT));
  NodePtr const_node = sub_graph->AddNode(const_op);
  ASSERT_NE(const_node, nullptr);
  (void)ge::GraphUtils::AddEdge(const_node->GetOutDataAnchor(0), parent_node->GetInDataAnchor(0));

  OpDescPtr data_op = std::make_shared<OpDesc>("sub_data", "Data");
  data_op->AddInputDesc("x", GeTensorDesc(GeShape({1}), FORMAT_ND, DT_FLOAT));
  data_op->AddOutputDesc("y", GeTensorDesc(GeShape({1}), FORMAT_ND, DT_FLOAT));
  (void)ge::AttrUtils::SetInt(data_op, ge::ATTR_NAME_PARENT_NODE_INDEX, static_cast<uint32_t>(0));
  NodePtr data_node = sub_graph->AddNode(data_op);
  ASSERT_NE(data_node, nullptr);

  uint32_t recursion_count = 0;
  EXPECT_TRUE(CheckWeightTypeQualifiedWithCount(data_node, "Const", recursion_count));
}

TEST_F(UTEST_op_info_common_unittest, IsSuppoertedFormat_cur_sub_format_not_supported) {
  ge::Format cur_heavy_format = ge::FORMAT_FRACTAL_NZ;
  uint32_t cur_sub_format = 2;
  vector<ge::Format> input_formats = {ge::FORMAT_FRACTAL_NZ};
  vector<uint32_t> input_sub_formats = {1};
  bool ret = fe::IsSuppoertedFormat(cur_heavy_format, cur_sub_format, input_formats, input_sub_formats);
  EXPECT_FALSE(ret);
}

TEST_F(UTEST_op_info_common_unittest, OpTensorUtils_VerifyTensor_dim_invalid) {
  vector<int64_t> dims = {-1, 2, 3};
  Status ret = OpTensorUtils::VerifyTensor(dims, ge::DT_FLOAT);
  EXPECT_NE(ret, fe::SUCCESS);
}

TEST_F(UTEST_op_info_common_unittest, OpTensorUtils_VerifyTensor_datatype_invalid) {
  vector<int64_t> dims = {1, 2, 3};
  Status ret = OpTensorUtils::VerifyTensor(dims, ge::DT_UNDEFINED);
  EXPECT_NE(ret, fe::SUCCESS);
}

TEST_F(UTEST_op_info_common_unittest, OpTensorUtils_CalcTensorSize_verify_failed) {
  vector<int64_t> dims = {-1, 2, 3};
  int64_t tensor_size = 0;
  Status ret = OpTensorUtils::CalcTensorSize(dims, ge::DT_FLOAT, 0, tensor_size);
  EXPECT_EQ(ret, fe::FAILED);
}

TEST_F(UTEST_op_info_common_unittest, OpTensorUtils_CalcTensorSize_get_size_failed) {
  vector<int64_t> dims = {4611686018427387903LL, 2};
  int64_t tensor_size = 0;
  Status ret = OpTensorUtils::CalcTensorSize(dims, ge::DT_FLOAT, 0, tensor_size);
  EXPECT_EQ(ret, fe::FAILED);
}
