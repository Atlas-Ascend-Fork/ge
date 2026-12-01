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
#include <list>
#include "graph/ge_tensor.h"
#include "graph/op_desc.h"
#include "graph/utils/graph_utils.h"
#include "graph/op_kernel_bin.h"
#define protected public
#define private public
#include "common/graph_comm.h"
#include "common/fusion_op_comm.h"
#include "common/aicore_util_types.h"
#include "common/graph/fe_graph_utils.h"

#undef private
#undef protected

using namespace std;
using namespace fe;
using namespace ge;

class graph_comm_st : public testing::Test {
 public:
 protected:
  void SetUp() {}
  void TearDown() {}

  static ComputeGraphPtr CreateEmptyOriginGraph() {
    ComputeGraphPtr graph = std::make_shared<ComputeGraph>("empty_graph");
    return graph;
  }

  static ComputeGraphPtr CreateOriginGraph() {
    ComputeGraphPtr graph = std::make_shared<ComputeGraph>("origin_graph");
    std::string session_graph_id = "123456";
    // session_graph_id
    ge::AttrUtils::SetStr(graph, "session_graph_id", session_graph_id);
    // Node
    OpDescPtr bn_op = std::make_shared<OpDesc>("batchnormal", "BatchNorm");
    OpDescPtr relu_op = std::make_shared<OpDesc>("relu", "Activation");

    // add descriptor
    vector<int64_t> dims = {1, 2, 3, 4};
    GeShape shape(dims);

    GeTensorDesc in_desc1(shape);
    in_desc1.SetOriginFormat(FORMAT_NCHW);
    in_desc1.SetFormat(FORMAT_NCHW);
    in_desc1.SetDataType(DT_FLOAT16);
    relu_op->AddInputDesc("x", in_desc1);

    GeTensorDesc out_desc1(shape);
    out_desc1.SetOriginFormat(FORMAT_HWCN);
    out_desc1.SetFormat(FORMAT_HWCN);
    out_desc1.SetDataType(DT_FLOAT16);
    relu_op->AddOutputDesc("y", out_desc1);

    GeTensorDesc in_desc2(shape);
    in_desc2.SetOriginFormat(FORMAT_FRACTAL_Z);
    in_desc2.SetFormat(FORMAT_FRACTAL_Z);
    in_desc2.SetDataType(DT_FLOAT16);
    bn_op->AddInputDesc("x", in_desc2);

    GeTensorDesc out_desc2(shape);
    out_desc2.SetOriginFormat(FORMAT_NHWC);
    out_desc2.SetFormat(FORMAT_NHWC);
    out_desc2.SetDataType(DT_FLOAT16);
    bn_op->AddOutputDesc("y", out_desc2);

    NodePtr bn_node = graph->AddNode(bn_op);
    bn_node->AddSendEventId(123);
    bn_node->AddSendEventId(234);
    bn_node->AddSendEventId(345);
    NodePtr relu_node = graph->AddNode(relu_op);
    relu_node->AddRecvEventId(234);
    relu_node->AddRecvEventId(345);
    ge::GraphUtils::AddEdge(bn_node->GetOutDataAnchor(0), relu_node->GetInDataAnchor(0));
    return graph;
  }

  static ComputeGraphPtr CreateOriginGraph2() {
    ComputeGraphPtr graph = std::make_shared<ComputeGraph>("origin_graph");
    std::string session_graph_id = "123456";
    // session_graph_id
    ge::AttrUtils::SetStr(graph, "session_graph_id", session_graph_id);
    // Node
    OpDescPtr bn_op = std::make_shared<OpDesc>("batchnormal", "BatchNorm");
    OpDescPtr relu_op = std::make_shared<OpDesc>("relu", "Activation");
    OpDescPtr netout_op = std::make_shared<OpDesc>("netoutput", "NetOutput");

    // add descriptor
    vector<int64_t> dims = {1, 2, 3, 4};
    GeShape shape(dims);

    GeTensorDesc in_desc1(shape);
    in_desc1.SetOriginFormat(FORMAT_NCHW);
    in_desc1.SetFormat(FORMAT_NCHW);
    in_desc1.SetDataType(DT_FLOAT16);
    relu_op->AddInputDesc("x", in_desc1);

    GeTensorDesc out_desc1(shape);
    out_desc1.SetOriginFormat(FORMAT_HWCN);
    out_desc1.SetFormat(FORMAT_HWCN);
    out_desc1.SetDataType(DT_FLOAT16);
    relu_op->AddOutputDesc("y", out_desc1);

    GeTensorDesc in_desc2(shape);
    in_desc2.SetOriginFormat(FORMAT_FRACTAL_Z);
    in_desc2.SetFormat(FORMAT_FRACTAL_Z);
    in_desc2.SetDataType(DT_FLOAT16);
    bn_op->AddInputDesc("x", in_desc2);

    GeTensorDesc out_desc2(shape);
    out_desc2.SetOriginFormat(FORMAT_NHWC);
    out_desc2.SetFormat(FORMAT_NHWC);
    out_desc2.SetDataType(DT_FLOAT16);
    bn_op->AddOutputDesc("y", out_desc2);

    GeTensorDesc in_desc3(shape);
    in_desc3.SetOriginFormat(FORMAT_FRACTAL_Z);
    in_desc3.SetFormat(FORMAT_FRACTAL_Z);
    in_desc3.SetDataType(DT_FLOAT16);
    netout_op->AddInputDesc("x", in_desc3);

    GeTensorDesc out_desc3(shape);
    out_desc3.SetOriginFormat(FORMAT_NHWC);
    out_desc3.SetFormat(FORMAT_NHWC);
    out_desc3.SetDataType(DT_FLOAT16);
    netout_op->AddOutputDesc("y", out_desc3);

    NodePtr bn_node = graph->AddNode(bn_op);
    NodePtr relu_node = graph->AddNode(relu_op);
    NodePtr netout_node = graph->AddNode(netout_op);
    ge::GraphUtils::AddEdge(bn_node->GetOutDataAnchor(0), relu_node->GetInDataAnchor(0));
    ge::GraphUtils::AddEdge(relu_node->GetOutDataAnchor(0), netout_node->GetInDataAnchor(0));
    return graph;
  }
  // AUTO GEN PLEASE DO NOT MODIFY IT
};

TEST_F(graph_comm_st, set_Batch_bind_only) {
  ComputeGraphPtr graph = std::make_shared<ComputeGraph>("test");
  OpDescPtr conv_desc = std::make_shared<OpDesc>("conv", "Conv2D");
  ge::AttrUtils::SetInt(conv_desc, ge::ATTR_NAME_IMPLY_TYPE, static_cast<int64_t>(domi::ImplyType::TVM));
  AttrUtils::SetBool(conv_desc, "_is_n_batch_split", true);
  NodePtr conv_node = graph->AddNode(conv_desc);
  const char tbe_bin[] = "tbe_bin";
  vector<char> buffer(tbe_bin, tbe_bin + strlen(tbe_bin));
  ge::OpKernelBinPtr tbe_kernel_ptr = std::make_shared<ge::OpKernelBin>(conv_node->GetName(), std::move(buffer));
  conv_node->GetOpDesc()->SetExtAttr(OP_EXTATTR_NAME_TBE_KERNEL, tbe_kernel_ptr);
  auto fusion_op_common = std::make_shared<FusionOpComm>();
  vector<ge::NodePtr> fus_nodelist;
  fus_nodelist.push_back(conv_node);
  OpDescPtr new_conv_desc = std::shared_ptr<OpDesc>(new (std::nothrow) OpDesc());
  fusion_op_common->SetTBEFusionOp(fus_nodelist, new_conv_desc, "engineName", "");
  bool is_batch = false;
  AttrUtils::GetBool(conv_desc, "_is_n_batch_split", is_batch);
  EXPECT_EQ(is_batch, true);
}

// graph_comm.cc:1275 - CollectSwitchInMaxDeepth depth exceeds max
TEST_F(graph_comm_st, collect_switch_in_max_deepth_exceed) {
  GraphComm graph_comm(AI_CORE_NAME);
  ge::NodePtr cur_node = nullptr;
  std::vector<ge::NodePtr> to_fold_nodes;
  uint8_t switch_deepth = 0;
  bool exist_switch = false;
  graph_comm.CollectSwitchInMaxDeepth(cur_node, to_fold_nodes, 8, switch_deepth, exist_switch);
  EXPECT_FALSE(exist_switch);
}

// graph_comm.cc:638 - MergeFusionNodeOutputEdgeList duplicate dst hit log
TEST_F(graph_comm_st, MergeFusionNodeOutputEdgeList_dup_dst_hit_log) {
  GraphComm graph_comm(AI_CORE_NAME);
  ComputeGraphPtr graph = std::make_shared<ComputeGraph>("test");
  vector<int64_t> dims = {1, 2, 3, 4};
  GeShape shape(dims);
  GeTensorDesc desc(shape);

  OpDescPtr src_op = std::make_shared<OpDesc>("src", "Cast");
  src_op->AddInputDesc("x", desc);
  src_op->AddOutputDesc("y", desc);
  OpDescPtr dst_op = std::make_shared<OpDesc>("dst", "Cast");
  dst_op->AddInputDesc("x", desc);
  dst_op->AddOutputDesc("y", desc);
  OpDescPtr fus_op = std::make_shared<OpDesc>("fus", "FusionOp");
  fus_op->AddInputDesc("x", desc);
  fus_op->AddOutputDesc("y", desc);

  NodePtr src_node = graph->AddNode(src_op);
  NodePtr dst_node = graph->AddNode(dst_op);
  NodePtr fus_node = graph->AddNode(fus_op);
  ASSERT_NE(src_node, nullptr);
  ASSERT_NE(dst_node, nullptr);
  ASSERT_NE(fus_node, nullptr);

  ge::OutDataAnchorPtr src_out = src_node->GetOutDataAnchor(0);
  ge::InDataAnchorPtr dst_in = dst_node->GetInDataAnchor(0);
  (void)ge::GraphUtils::AddEdge(src_out, dst_in);

  fe::FusionDataFlow dataflow;
  dataflow.edge.first = src_out;
  dataflow.edge.second = dst_in;
  dataflow.node_dataindex_pair.first = "dst:0";
  dataflow.node_dataindex_pair.second = dst_in;
  std::vector<fe::FusionDataFlow> edge_list = {dataflow, dataflow};

  Status ret = graph_comm.MergeFusionNodeOutputEdgeList(fus_node, edge_list);
  EXPECT_EQ(ret, fe::SUCCESS);
}
