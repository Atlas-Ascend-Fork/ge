/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#define protected public
#include "graph/ge_tensor.h"
#include "graph/node.h"
#include "graph/op_desc.h"
#include "graph/utils/graph_utils.h"
#undef protected
#include "tensor_engine/tbe_op_info.h"

#define private public
#include "assemble_json/te_json_assemble.h"
#undef private
#undef public
#include "assemble_json/te_json_utils.h"

namespace te {
namespace fusion {
using nlohmann::json;
namespace {}  // namespace

TEST(AscJsonAssembleUT, gen_inputs_link_key_null_node) {
  std::vector<std::string> inputsLinkKeyList;
  EXPECT_FALSE(TeJsonAssemble::GenInputsLinkKey(nullptr, 0, {"Add"}, inputsLinkKeyList, {}, {}));
  EXPECT_TRUE(inputsLinkKeyList.empty());
}

TEST(AscJsonAssembleUT, gen_inputs_link_key_single_node) {
  ge::OpDescPtr opDesc = std::make_shared<ge::OpDesc>("node", "Add");
  ge::Node node(opDesc, nullptr);
  std::unordered_set<ge::Node *> allNodes = {&node};
  std::vector<std::string> inputsLinkKeyList;
  EXPECT_TRUE(TeJsonAssemble::GenInputsLinkKey(&node, 0, {"Add"}, inputsLinkKeyList, allNodes, {}));
  EXPECT_TRUE(inputsLinkKeyList.empty());
}

TEST(AscJsonAssembleUT, gen_inputs_link_key_unconnected_input) {
  ge::ComputeGraphPtr graph = std::make_shared<ge::ComputeGraph>("g1");
  ge::OpDescPtr opDesc = std::make_shared<ge::OpDesc>("node", "Add");
  opDesc->AddInputDesc(ge::GeTensorDesc());
  ge::NodePtr node = graph->AddNode(opDesc);
  ge::OpDescPtr otherDesc = std::make_shared<ge::OpDesc>("other", "Add");
  ge::NodePtr other = graph->AddNode(otherDesc);

  std::unordered_set<ge::Node *> allNodes = {node.get(), other.get()};
  std::vector<std::string> inputsLinkKeyList;
  EXPECT_TRUE(
      TeJsonAssemble::GenInputsLinkKey(node.get(), 0, {"Add"}, inputsLinkKeyList, allNodes, {node.get(), other.get()}));
  EXPECT_TRUE(inputsLinkKeyList.empty());
}

TEST(AscJsonAssembleUT, generate_output_link_key_null_anchor) {
  std::vector<std::string> verifyOpTypeList = {"Add"};
  InOutToJsonParam param("key", 0, verifyOpTypeList, nullptr, nullptr);
  json outputDescJson;
  TeJsonAssemble::GenerateOutputLinkKey({}, ge::OutDataAnchorPtr(), 0, param, {}, outputDescJson);
  EXPECT_TRUE(outputDescJson.is_null());
}

TEST(AscJsonAssembleUT, generate_output_link_key_index_out_of_range) {
  ge::ComputeGraphPtr graph = std::make_shared<ge::ComputeGraph>("g2");
  ge::OpDescPtr opDesc = std::make_shared<ge::OpDesc>("node", "Add");
  opDesc->AddOutputDesc(ge::GeTensorDesc());
  ge::NodePtr node = graph->AddNode(opDesc);

  std::vector<std::string> verifyOpTypeList = {"Add"};
  InOutToJsonParam param("key", 1, verifyOpTypeList, nullptr, node.get());
  json outputDescJson;
  TeJsonAssemble::GenerateOutputLinkKey({node.get()}, node->GetOutDataAnchor(0), 0, param, {node.get()},
                                        outputDescJson);
  EXPECT_TRUE(outputDescJson.is_null());
}

TEST(AscJsonAssembleUT, get_peer_outputs_order_without_input) {
  ge::ComputeGraphPtr graph = std::make_shared<ge::ComputeGraph>("g_no_input");
  ge::OpDescPtr opDesc = std::make_shared<ge::OpDesc>("node", "Add");
  ge::NodePtr node = graph->AddNode(opDesc);

  std::unordered_set<ge::Node *> allNodes = {node.get()};
  std::map<size_t, int64_t> peerOutputsOrder;
  TeJsonAssemble::GetPeerOutputsOrder(node.get(), allNodes, peerOutputsOrder);
  EXPECT_TRUE(peerOutputsOrder.empty());
}

TEST(AscJsonAssembleUT, get_peer_outputs_order_add_type) {
  ge::ComputeGraphPtr graph = std::make_shared<ge::ComputeGraph>("g3");
  ge::OpDescPtr inDesc1 = std::make_shared<ge::OpDesc>("in1", "Mul");
  inDesc1->AddOutputDesc(ge::GeTensorDesc());
  ge::NodePtr in1 = graph->AddNode(inDesc1);
  ge::OpDescPtr inDesc2 = std::make_shared<ge::OpDesc>("in2", "Mul");
  inDesc2->AddOutputDesc(ge::GeTensorDesc());
  ge::NodePtr in2 = graph->AddNode(inDesc2);
  ge::OpDescPtr outDesc = std::make_shared<ge::OpDesc>("out", "Add");
  outDesc->AddInputDesc(ge::GeTensorDesc());
  outDesc->AddInputDesc(ge::GeTensorDesc());
  ge::NodePtr out = graph->AddNode(outDesc);
  ge::GraphUtils::AddEdge(in1->GetOutDataAnchor(0), out->GetInDataAnchor(0));
  ge::GraphUtils::AddEdge(in2->GetOutDataAnchor(0), out->GetInDataAnchor(1));

  std::unordered_set<ge::Node *> allNodes = {in1.get(), in2.get(), out.get()};
  std::map<size_t, int64_t> peerOutputsOrder;
  TeJsonAssemble::GetPeerOutputsOrder(out.get(), allNodes, peerOutputsOrder);
  EXPECT_EQ(peerOutputsOrder.size(), 2U);
  EXPECT_EQ(peerOutputsOrder[0], 0);
  EXPECT_EQ(peerOutputsOrder[1], 0);
}

TEST(AscJsonAssembleUT, outputs_desc_to_json_process_invalid_index) {
  ge::ComputeGraphPtr graph = std::make_shared<ge::ComputeGraph>("g4");
  ge::OpDescPtr opDesc = std::make_shared<ge::OpDesc>("node", "Add");
  opDesc->AddOutputDesc(ge::GeTensorDesc());
  ge::NodePtr node = graph->AddNode(opDesc);
  auto tbeOpInfo = std::make_shared<TbeOpInfo>("node", "module", "Add", "AiCore");

  std::vector<std::string> verifyOpTypeList = {"Add"};
  InOutToJsonParam param("key", 0, verifyOpTypeList, tbeOpInfo, node.get());
  json outJson;
  TeJsonAssemble::OutputsDescToJsonProcess(outJson, {node.get()}, param, 1, ge::OutDataAnchorPtr(), 0, {node.get()});
  EXPECT_TRUE(outJson.is_null());
}

TEST(AscJsonAssembleUT, generate_soc_info_json_empty) {
  json socInfoJson;
  TeJsonAssemble::GenerateSocInfoJson({}, socInfoJson);
  EXPECT_TRUE(socInfoJson.is_null());
}

TEST(AscJsonAssembleUT, generate_json_by_nodes_empty) {
  json jsonData;
  EXPECT_FALSE(TeJsonAssemble::GenerateJsonByNodes({}, jsonData));
}

TEST(AscJsonAssembleUT, generate_prebuild_json_and_kernel_name_empty) {
  std::string jsonStr;
  std::string kernelName;
  EXPECT_FALSE(TeJsonAssemble::GeneratePrebuildJsonAndKernelName({}, jsonStr, kernelName));
}

TEST(AscJsonAssembleUT, gen_datadesc_json_null_node) {
  json jsonStr;
  std::vector<ge::Node *> nodes = {nullptr};
  EXPECT_TRUE(TeJsonAssemble::GenDatadescJson(nodes, jsonStr));
}

TEST(AscJsonUtilsUT, generate_fusion_name) {
  json jsonData = json::parse(
      R"({"op_list":[{"type":"Data","func_name":"data_func"},{"type":"Add","func_name":"add_func"},{"func_name":"no_type"}]})");
  std::string fusionName;
  TeJsonUtils::GenerateFusionName(jsonData, fusionName);
  EXPECT_EQ(fusionName, "_add_func_no_type");

  std::string emptyName;
  TeJsonUtils::GenerateFusionName(json::object(), emptyName);
  EXPECT_TRUE(emptyName.empty());
}

TEST(AscJsonUtilsUT, check_if_output_node) {
  json jsonData = json::parse(R"({"op_list":[{"no_input":"x"},{"input_desc":[{"name":"out1"},{"name":"out2"}]}]})");
  EXPECT_TRUE(TeJsonUtils::CheckIfOutputNode("out2", jsonData));
  EXPECT_FALSE(TeJsonUtils::CheckIfOutputNode("not_exist", jsonData));
  EXPECT_FALSE(TeJsonUtils::CheckIfOutputNode("out1", json::object()));
}

TEST(AscJsonUtilsUT, delete_values_from_json) {
  json nodeJson = json::parse(R"([{"caxis":1,"name":"a"},null,{"name":"b"},{"caxis":2}])");
  TeJsonUtils::DeleteValuesFromJson("caxis", nodeJson);
  for (const auto &item : nodeJson) {
    if (!item.is_null()) {
      EXPECT_FALSE(item.contains("caxis"));
    }
  }

  json nullJson;
  TeJsonUtils::DeleteValuesFromJson("caxis", nullJson);
  EXPECT_TRUE(nullJson.is_null());
}

TEST(AscJsonUtilsUT, filter_json_value_from_json_list_by_key) {
  json jsonList = json::parse(R"([{"key":"abc_1"},{"other":"x"},{"key":"xyz"},{"key":"abc_2"}])");
  EXPECT_TRUE(TeJsonUtils::FilterJsonValueFromJsonListByKey("key", "abc", jsonList));
  EXPECT_EQ(jsonList.size(), 2U);

  json emptyResult = json::parse(R"([{"key":"xyz"}])");
  EXPECT_FALSE(TeJsonUtils::FilterJsonValueFromJsonListByKey("key", "abc", emptyResult));
  EXPECT_TRUE(emptyResult.empty());
}

}  // namespace fusion
}  // namespace te
