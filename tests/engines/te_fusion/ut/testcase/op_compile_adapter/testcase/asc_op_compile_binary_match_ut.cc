/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include "common/tbe_op_info_cache.h"
#include "graph/compute_graph.h"
#include "graph/utils/attr_utils.h"
#include "python_adapter/python_adapter_manager.h"
#include "te_llt_utils.h"

#define private public
#include "binary/binary_manager.h"
#include "binary/shape_generalization.h"
#undef private
#undef public

namespace te {
namespace fusion {
namespace {

using nlohmann::json;

json MakeSingleRange(int64_t low, int64_t high) {
  return json::array({json::array({low, high})});
}

}  // namespace

TEST(AscBinaryMatchUT, match_range_bin_without_key_support_all) {
  json opValue;
  json binValue;
  opValue[RANGE] = MakeSingleRange(1, 8);
  EXPECT_TRUE(BinaryManager::MatchRangeOriRange(RANGE, opValue, binValue));
}

TEST(AscBinaryMatchUT, match_range_op_without_key_not_supported) {
  json opValue;
  json binValue;
  binValue[RANGE] = MakeSingleRange(1, 8);
  EXPECT_FALSE(BinaryManager::MatchRangeOriRange(RANGE, opValue, binValue));
}

TEST(AscBinaryMatchUT, match_range_bin_invalid_format) {
  json opValue;
  json binValue;
  opValue[RANGE] = MakeSingleRange(1, 8);
  binValue[RANGE] = json::array({json::array({1})});
  EXPECT_FALSE(BinaryManager::MatchRangeOriRange(RANGE, opValue, binValue));
}

TEST(AscBinaryMatchUT, match_range_op_invalid_format) {
  json opValue;
  json binValue;
  binValue[RANGE] = MakeSingleRange(1, 8);
  opValue[RANGE] = json::object({{"low", 1}, {"high", 8}});
  EXPECT_FALSE(BinaryManager::MatchRangeOriRange(RANGE, opValue, binValue));
}

TEST(AscBinaryMatchUT, match_range_op_inside_bin_range) {
  json opValue;
  json binValue;
  binValue[RANGE] = json::array({json::array({1, 8}), json::array({16, 32})});
  opValue[RANGE] = MakeSingleRange(2, 7);
  EXPECT_TRUE(BinaryManager::MatchRangeOriRange(RANGE, opValue, binValue));
}

TEST(AscBinaryMatchUT, match_range_op_outside_bin_range) {
  json opValue;
  json binValue;
  binValue[RANGE] = MakeSingleRange(1, 8);
  opValue[RANGE] = MakeSingleRange(2, 16);
  EXPECT_FALSE(BinaryManager::MatchRangeOriRange(RANGE, opValue, binValue));
}

TEST(AscBinaryMatchUT, match_range_unlimited_is_expanded) {
  json opValue;
  json binValue;
  binValue[RANGE] = MakeSingleRange(0, -1);
  opValue[RANGE] = MakeSingleRange(std::numeric_limits<int64_t>::min(), std::numeric_limits<int64_t>::max());
  EXPECT_TRUE(BinaryManager::MatchRangeOriRange(RANGE, opValue, binValue));
}

TEST(AscBinaryMatchUT, get_const_value_key_not_exist) {
  json constJson;
  constJson["other"] = 1;
  std::string dtype = "origin";
  json valueJson = json::array({1});
  BinaryManager::GetConstValue(CONST_VALUE, dtype, valueJson, constJson);
  EXPECT_EQ(dtype, "origin");
  EXPECT_EQ(valueJson, json::array({1}));
}

TEST(AscBinaryMatchUT, get_const_value_normal) {
  json constJson;
  constJson[CONST_VALUE] = {{DTYPE, "int32"}, {CONST_VALUE, 5}};
  std::string dtype;
  json valueJson;
  BinaryManager::GetConstValue(CONST_VALUE, dtype, valueJson, constJson);
  EXPECT_EQ(dtype, "int32");
  EXPECT_EQ(valueJson, json(5));
}

TEST(AscBinaryMatchUT, get_const_value_bad_dtype_type) {
  json constJson;
  constJson[CONST_VALUE] = {{DTYPE, 123}, {CONST_VALUE, 5}};
  std::string dtype = "origin";
  json valueJson;
  BinaryManager::GetConstValue(CONST_VALUE, dtype, valueJson, constJson);
  EXPECT_EQ(dtype, "origin");
  EXPECT_TRUE(valueJson.is_null());
}

TEST(AscBinaryMatchUT, get_const_value_missing_fields) {
  json constJson;
  constJson[CONST_VALUE] = json::object();
  std::string dtype = "origin";
  json valueJson;
  BinaryManager::GetConstValue(CONST_VALUE, dtype, valueJson, constJson);
  EXPECT_EQ(dtype, "origin");
  EXPECT_TRUE(valueJson.is_null());
}

TEST(AscBinaryMatchUT, match_const_value_empty_json) {
  EXPECT_TRUE(BinaryManager::MatchConstValue(json()));
}

TEST(AscBinaryMatchUT, match_const_value_with_const_value) {
  json binValue;
  binValue[CONST_VALUE] = {{DTYPE, "int32"}, {CONST_VALUE, 5}};
  EXPECT_FALSE(BinaryManager::MatchConstValue(binValue));
}

TEST(AscBinaryMatchUT, match_const_value_with_const_value_range) {
  json binValue;
  binValue[CONST_VALUE_RANGE] = {{DTYPE, "int32"}, {CONST_VALUE_RANGE, {{1, 5}}}};
  EXPECT_FALSE(BinaryManager::MatchConstValue(binValue));
}

TEST(AscBinaryMatchUT, reject_invalid_binary_parameter_modes) {
  BinaryInfoBase info;
  for (const auto &key : {"optionalInputMode", "dynamicParamMode"}) {
    SCOPED_TRACE(key);
    EXPECT_FALSE(info.ProcessSingleOpBinaryInfo("Relu", {{"simplifiedKeyMode", 0}, {key, "invalid"}}));
    EXPECT_FALSE(info.ProcessSingleOpBinaryInfo("Relu", {{"simplifiedKeyMode", 0}, {key, 1}}));
  }
  EXPECT_FALSE(info.ProcessSingleOpBinaryInfo("Relu", {{"simplifiedKeyMode", "0"}}));
  EXPECT_FALSE(info.ProcessSingleOpBinaryInfo("Relu", {{"simplifiedKeyMode", 0}, {"params", json::object()}}));
}

TEST(AscBinaryMatchUT, input_modes_keep_null_placeholder_before_dynamic_input) {
  BinaryInfoBase info;
  DtypeFormatMode mode;
  const json params = json::parse(R"({"inputs":[null,[{"dtypeMode":"bit","formatMode":"agnostic"}]]})");
  ASSERT_TRUE(info.GenerateInOutPutMode("Add", INPUTS, params, mode));
  EXPECT_EQ(mode.count, 2U);
  EXPECT_EQ(mode.dTypeMode, std::vector<std::string>({"normal", "bit"}));
  EXPECT_EQ(mode.formatMode, std::vector<std::string>({"normal", "agnostic"}));
}

TEST(AscBinaryMatchUT, invalid_dtype_or_format_does_not_replace_input_modes) {
  BinaryInfoBase info;
  DtypeFormatMode mode{};
  EXPECT_FALSE(info.GenerateInOutPutMode("Add", INPUTS, {{INPUTS, json::object()}}, mode));
  for (const auto &key : {"dtypeMode", "formatMode"}) {
    SCOPED_TRACE(key);
    for (const auto &value : {json(1), json("unsupported")}) {
      const json params = {{INPUTS, json::array({json::object(), json{{key, value}}})}};
      EXPECT_FALSE(info.GenerateInOutPutMode("Add", INPUTS, params, mode));
      EXPECT_TRUE(mode.dTypeMode.empty());
      EXPECT_TRUE(mode.formatMode.empty());
    }
  }
}

TEST(AscBinaryMatchUT, malformed_binary_entry_never_registers_a_key) {
  BinaryInfoBase info;
  std::unordered_map<std::string, std::string> paths;
  for (const auto &entry : {R"([{"jsonPath":"add.json"}])", R"([{"simplifiedKey":"key","jsonPath":"add.json"}])",
                            R"([{"simplifiedKey":["key"],"jsonPath":123}])"}) {
    SCOPED_TRACE(entry);
    EXPECT_FALSE(info.GenerateSimpleKeyList("Add", json::parse(entry), paths));
    EXPECT_TRUE(paths.empty());
  }
}

TEST(AscBinaryMatchUT, dynamic_reuse_requires_unbounded_inputs_and_outputs) {
  auto graph = std::make_shared<ge::ComputeGraph>("dynamic_reuse");
  auto desc = std::make_shared<ge::OpDesc>("reuse_relu", "Relu");
  ge::GeTensorDesc tensor(ge::GeShape({-1, -1}), ge::FORMAT_ND, ge::DT_FLOAT16);
  tensor.SetShapeRange({{0, -1}, {1, -1}});
  desc->AddInputDesc(tensor);
  desc->AddOutputDesc(tensor);
  auto node = graph->AddNode(desc);
  ASSERT_NE(node, nullptr);
  auto task = std::make_shared<OpBuildTask>();
  task->opNodes = {node.get()};
  EXPECT_TRUE(BinaryManager::IsSpecShapeAndRange(task));
  desc->MutableOutputDesc(0)->SetShapeRange({{0, -1}, {1, 64}});
  EXPECT_FALSE(BinaryManager::IsSpecShapeAndRange(task));
}

TEST(AscBinaryMatchUT, dynamic_reuse_requires_every_node_to_have_unknown_shape) {
  auto graph = std::make_shared<ge::ComputeGraph>("dynamic_reuse");
  auto node = graph->AddNode(std::make_shared<ge::OpDesc>("reuse_relu", "Relu"));
  ASSERT_NE(node, nullptr);
  auto task = std::make_shared<OpBuildTask>();
  task->opNodes = {node.get()};
  auto &cache = TbeOpInfoCache::Instance();
  EXPECT_FALSE(BinaryManager::IsDynamicNodes(task));
  auto info = std::make_shared<TbeOpInfo>(node->GetName(), "impl", "Relu", "AiCore");
  info->SetIsUnknownShape(false);
  cache.UpdateTbeOpInfo(node->GetName(), info);
  EXPECT_FALSE(BinaryManager::IsDynamicNodes(task));
  info->SetIsUnknownShape(true);
  EXPECT_TRUE(BinaryManager::IsDynamicNodes(task));
  cache.FinalizeSessionInfo(node->GetName());
}

TEST(AscBinaryMatchUT, generalization_selects_tensor_by_index_and_preserves_attributes) {
  auto info = std::make_shared<TbeOpInfo>("relu", "impl", "Relu", "AiCore");
  const json tensor = {{DTYPE, "float16"}, {FORMAT, "ND"}, {SHAPE, {-1, 16}}};
  const json inputs = json::array({json::array({json::object(), tensor})});
  json binary = {{"name", "x"}};
  ASSERT_TRUE(ShapeGeneralization::BinaryGeneralizeWithRegisterFuncFusionOp(inputs, binary, 1, info));
  EXPECT_EQ(binary.at("name"), "x");
  EXPECT_EQ(binary.at(SHAPE), tensor.at(SHAPE));
  EXPECT_EQ(binary.at(DTYPE), tensor.at(DTYPE));
  EXPECT_EQ(binary.at(FORMAT), tensor.at(FORMAT));
  EXPECT_FALSE(ShapeGeneralization::BinaryGeneralizeWithRegisterFuncFusionOp(json::array({tensor}), binary, 0, info));
}

TEST(AscBinaryMatchUT, match_l1_params_all_default) {
  EXPECT_TRUE(BinaryManager::MatchL1Params(json(), json()));
}

TEST(AscBinaryMatchUT, match_l1_params_mismatch) {
  json binValue;
  json opValue;
  binValue[L1_ADDR_OFFSET] = 1;
  opValue[L1_ADDR_OFFSET] = 2;
  EXPECT_FALSE(BinaryManager::MatchL1Params(binValue, opValue));
}

TEST(AscBinaryMatchUT, match_l1_params_match) {
  json binValue;
  binValue[L1_ADDR_OFFSET] = 1;
  binValue[USE_L1_WORKSPACE] = 2;
  binValue[L1_ADDR_FLAG] = 1;
  binValue[L1_FUSION_TYPE] = 0;
  binValue[L1_WORKSPACE_SIZE] = 1024;
  binValue[L1_VALID_SIZE] = 512;
  EXPECT_TRUE(BinaryManager::MatchL1Params(binValue, binValue));
}

TEST(AscBinaryMatchUT, match_non_range_params_empty) {
  EXPECT_TRUE(BinaryManager::MatchNonRangeParams(json(), json()));
}

TEST(AscBinaryMatchUT, match_non_range_params_ori_format_mismatch) {
  json binValue;
  json opValue;
  binValue[ORI_FORMAT] = "NCHW";
  opValue[ORI_FORMAT] = "NHWC";
  EXPECT_FALSE(BinaryManager::MatchNonRangeParams(binValue, opValue));
}

TEST(AscBinaryMatchUT, match_non_range_params_ori_shape_wildcard) {
  json binValue;
  binValue[ORI_SHAPE] = json::array({-2});
  EXPECT_TRUE(BinaryManager::MatchNonRangeParams(binValue, json()));
}

TEST(AscBinaryMatchUT, match_non_range_params_ori_shape_mismatch) {
  json binValue;
  binValue[ORI_SHAPE] = json::array({1, 2});
  EXPECT_FALSE(BinaryManager::MatchNonRangeParams(binValue, json()));
}

TEST(AscBinaryMatchUT, match_non_range_params_ori_shape_partial_dynamic) {
  json binValue;
  json opValue;
  binValue[ORI_SHAPE] = json::array({1, -1});
  opValue[ORI_SHAPE] = json::array({1, 3});
  EXPECT_TRUE(BinaryManager::MatchNonRangeParams(binValue, opValue));
}

TEST(AscBinaryMatchUT, match_non_range_params_addr_type_mismatch) {
  json binValue;
  json opValue;
  binValue[ADDR_TYPE] = 1;
  opValue[ADDR_TYPE] = 2;
  EXPECT_FALSE(BinaryManager::MatchNonRangeParams(binValue, opValue));
}

TEST(AscBinaryMatchUT, match_single_input_output_empty) {
  std::vector<uint32_t> optional;
  EXPECT_TRUE(BinaryManager::MatchSingleInputOutput(json(), json(), optional, 0));
}

TEST(AscBinaryMatchUT, match_single_input_output_const_value_reject) {
  json binValue;
  binValue[CONST_VALUE] = {{DTYPE, "int32"}, {CONST_VALUE, 5}};
  std::vector<uint32_t> optional;
  EXPECT_FALSE(BinaryManager::MatchSingleInputOutput(json(), binValue, optional, 0));
}

TEST(AscBinaryMatchUT, match_single_input_output_optional_dtype_mismatch) {
  json opValue;
  json binValue;
  binValue[DTYPE] = "float16";
  opValue[DTYPE] = "float32";
  std::vector<uint32_t> optional = {0};
  EXPECT_FALSE(BinaryManager::MatchSingleInputOutput(opValue, binValue, optional, 0));
}

TEST(AscBinaryMatchUT, optional_tensor_requires_identical_format_and_shape) {
  const json binary = {{DTYPE, "float16"}, {FORMAT, "ND"}, {SHAPE, {2, 16}}};
  EXPECT_TRUE(BinaryManager::MatchSingleInputOutput(binary, binary, {1}, 1));
  json op = binary;
  op[FORMAT] = "FRACTAL_NZ";
  EXPECT_FALSE(BinaryManager::MatchSingleInputOutput(op, binary, {1}, 1));
  op = binary;
  op[SHAPE] = {1, 16};
  EXPECT_FALSE(BinaryManager::MatchSingleInputOutput(op, binary, {1}, 1));
}

TEST(AscBinaryMatchUT, reject_binary_when_one_memory_layout_attribute_changes) {
  const json binary = {{USE_L1_WORKSPACE, 1},  {L1_ADDR_FLAG, 1},      {L1_WORKSPACE_SIZE, 1024}, {L1_VALID_SIZE, 512},
                       {IS_FIRST_LAYER, true}, {SLICE_OFFSET, {1, 0}}, {VALID_SHAPE, {2, 16}}};
  ASSERT_TRUE(BinaryManager::MatchNonRangeParams(binary, binary));
  for (const auto &key :
       {USE_L1_WORKSPACE, L1_ADDR_FLAG, L1_WORKSPACE_SIZE, L1_VALID_SIZE, IS_FIRST_LAYER, SLICE_OFFSET, VALID_SHAPE}) {
    SCOPED_TRACE(key);
    json op = binary;
    op.erase(key);
    EXPECT_FALSE(BinaryManager::MatchNonRangeParams(binary, op));
  }
}

TEST(AscBinaryMatchUT, match_inputs_outputs_both_missing) {
  EXPECT_TRUE(BinaryManager::MatchInputsOutputs(INPUTS, json(), json(), {}));
}

TEST(AscBinaryMatchUT, match_inputs_outputs_one_missing) {
  json opValue;
  opValue[INPUTS] = json::array();
  EXPECT_FALSE(BinaryManager::MatchInputsOutputs(INPUTS, opValue, json(), {}));
}

TEST(AscBinaryMatchUT, match_inputs_outputs_not_array) {
  json opValue;
  json binValue;
  opValue[INPUTS] = json::object();
  binValue[INPUTS] = json::array();
  EXPECT_FALSE(BinaryManager::MatchInputsOutputs(INPUTS, opValue, binValue, {}));
}

TEST(AscBinaryMatchUT, match_inputs_outputs_size_mismatch) {
  json opValue;
  json binValue;
  opValue[INPUTS] = json::array({json::object()});
  binValue[INPUTS] = json::array();
  EXPECT_FALSE(BinaryManager::MatchInputsOutputs(INPUTS, opValue, binValue, {}));
}

TEST(AscBinaryMatchUT, match_inputs_outputs_normal_match) {
  json opValue;
  json binValue;
  opValue[INPUTS] = json::array({json::object()});
  binValue[INPUTS] = json::array({json::object()});
  EXPECT_TRUE(BinaryManager::MatchInputsOutputs(INPUTS, opValue, binValue, {}));
}

TEST(AscBinaryMatchUT, match_inputs_outputs_bin_null_with_op_value) {
  json opValue;
  json binValue;
  opValue[INPUTS] = json::array({json::object()});
  binValue[INPUTS] = json::array({json()});
  EXPECT_FALSE(BinaryManager::MatchInputsOutputs(INPUTS, opValue, binValue, {}));
}

TEST(AscBinaryMatchUT, match_inputs_outputs_op_null_optional) {
  json opValue;
  json binValue;
  opValue[INPUTS] = json::array({json()});
  binValue[INPUTS] = json::array({json::object()});
  EXPECT_TRUE(BinaryManager::MatchInputsOutputs(INPUTS, opValue, binValue, {0}));
}

TEST(AscBinaryMatchUT, malformed_attributes_are_not_wildcards) {
  for (const auto &dtype : {"int", "float", "bool", "string", "list_int", "list_list_int"}) {
    SCOPED_TRACE(dtype);
    EXPECT_FALSE(BinaryManager::CompareSingleAttr(dtype, json::object(), json::object()));
  }
  EXPECT_FALSE(BinaryManager::CompareSingleAttr("list_int", {1, 2}, {1}));
  EXPECT_FALSE(BinaryManager::CompareSingleAttr("list_list_int", {{1, 2}}, {{1, 3}}));
  EXPECT_FALSE(BinaryManager::CompareSingleAttr("list_list_int", {{1, 2}}, {{1}}));
  EXPECT_FALSE(BinaryManager::CompareSingleAttr("list_list_int", {{1, 2}}, {{1, 2}, {3, 4}}));
}

TEST(AscBinaryMatchUT, reject_metadata_with_wrong_field_types) {
  BinaryManager manager;
  EXPECT_FALSE(manager.MatchDeterministic(json::object(), {{DETERMINISTIC, 1}}));
  EXPECT_FALSE(BinaryManager::MatchNonRangeParams({{ORI_FORMAT, 1}}, json::object()));
  EXPECT_FALSE(BinaryManager::MatchNonRangeParams({{ORI_SHAPE, "ND"}}, json::object()));
  EXPECT_FALSE(BinaryManager::MatchNonRangeParams({{SLICE_OFFSET, false}}, json::object()));
  EXPECT_FALSE(BinaryManager::MatchNonRangeParams({{ORI_SHAPE, {1, 16}}}, {{ORI_SHAPE, {16}}}));
}

TEST(AscBinaryMatchUT, fusion_normalization_preserves_impl_mode_and_node_determinism) {
  auto graph = std::make_shared<ge::ComputeGraph>("normalize");
  auto node = graph->AddNode(std::make_shared<ge::OpDesc>("reduce", "ReduceSum"));
  ASSERT_NE(node, nullptr);
  ASSERT_TRUE(ge::AttrUtils::SetStr(node->GetOpDesc(), kDeterministic, "1"));
  auto info = std::make_shared<TbeOpInfo>("reduce", "impl", "ReduceSum", "AiCore");
  info->SetNode(node);
  info->SetOpImplMode("high_precision");
  info->SetFlagUseInt64(true);
  info->AddAttrValue(TbeAttrValue("keep_dims", true));
  GeneralizedResult result;
  ASSERT_TRUE(ShapeGeneralization::GenerateNormalizeFusionAttrTmpJson(info, result, false, json::array()));
  EXPECT_EQ(result.staticJson.at(GRAPH_OP_PARAMS).at(0).at(IMPL_MODE), "high_precision");
  EXPECT_EQ(result.dynamicJson.at(GRAPH_OP_PARAMS).at(0).at(ATTRS).at(0).at(VALUE), true);
  EXPECT_EQ(result.dynamicJson.at(INT64_MODE), true);
  EXPECT_EQ(result.dynamicJson.at(DETERMINISTIC), "true");
  EXPECT_FALSE(ShapeGeneralization::GenerateNormalizeFusionAttrTmpJson(info, result, false, json::array({1})));
}

TEST(AscBinaryMatchUT, generalization_requires_cached_info_and_retains_absent_optional_input) {
  auto task = std::make_shared<OpBuildTask>();
  task->opNodes = {nullptr};
  GeneralizedResult result;
  EXPECT_FALSE(ShapeGeneralization::GeneralizeSingleOp(task, result));
  auto graph = std::make_shared<ge::ComputeGraph>("optional");
  auto node = graph->AddNode(std::make_shared<ge::OpDesc>("optional_bias", "BiasAdd"));
  ASSERT_NE(node, nullptr);
  task->opNodes = {node.get()};
  EXPECT_FALSE(ShapeGeneralization::GeneralizeSingleOp(task, result));
  auto info = std::make_shared<TbeOpInfo>("optional_bias", "impl", "BiasAdd", "AiCore");
  info->AddInput(TbeOpParam(TT_OPT, {}));
  auto &cache = TbeOpInfoCache::Instance();
  cache.UpdateTbeOpInfo(node->GetName(), info);
  EXPECT_TRUE(ShapeGeneralization::GeneralizeSingleOp(task, result));
  cache.FinalizeSessionInfo(node->GetName());
  EXPECT_EQ(result.staticJson.at(INPUTS), json::array({nullptr}));
  EXPECT_EQ(result.dynamicJson.at(INPUTS), json::array({nullptr}));
}

TEST(AscBinaryMatchUT, static_key_miss_retries_only_optional_inputs_as_null) {
  InitPyHandleStub();
  auto &adapter = PythonAdapterManager::Instance();
  ASSERT_TRUE(adapter.Initialize());
  BinaryManager manager;
  auto task = std::make_shared<OpBuildTask>();
  GeneralizedResult result;
  const json input = {{DTYPE, "float16"}};
  result.staticJson[INPUTS] = json::array({input, input});
  json binaries = json::array();
  EXPECT_FALSE(manager.BinaryMatchWithStaticKeyAndDynInfo(task, result, binaries));
  EXPECT_EQ(result.staticJson[INPUTS][1], input);
  result.optionalInputIdx = {1};
  EXPECT_FALSE(manager.BinaryMatchWithStaticKeyAndDynInfo(task, result, binaries));
  EXPECT_EQ(result.staticJson[INPUTS], json::array({input, nullptr}));
  result.staticJson.erase(INPUTS);
  EXPECT_FALSE(manager.MatchStaticKeyWithOptionalInputNull(task, binaries, result));
  EXPECT_TRUE(adapter.Finalize());
}

TEST(AscBinaryMatchUT, compare_single_attr_int) {
  EXPECT_TRUE(BinaryManager::CompareSingleAttr("int", json(5), json(5)));
  EXPECT_FALSE(BinaryManager::CompareSingleAttr("int", json(5), json(6)));
}

TEST(AscBinaryMatchUT, compare_single_attr_data_type_wildcard) {
  EXPECT_TRUE(BinaryManager::CompareSingleAttr("data_type", json(2), json(-1)));
}

TEST(AscBinaryMatchUT, compare_single_attr_float) {
  EXPECT_TRUE(BinaryManager::CompareSingleAttr(FLOAT, json(1.0f), json(1.0f + 1e-8f)));
  EXPECT_FALSE(BinaryManager::CompareSingleAttr(FLOAT, json(1.0f), json(2.0f)));
}

TEST(AscBinaryMatchUT, compare_single_attr_string_and_bool) {
  EXPECT_TRUE(BinaryManager::CompareSingleAttr("string", json("relu"), json("relu")));
  EXPECT_FALSE(BinaryManager::CompareSingleAttr("bool", json(true), json(false)));
}

TEST(AscBinaryMatchUT, compare_single_attr_list_int_with_wildcard) {
  EXPECT_TRUE(BinaryManager::CompareSingleAttr("list_int", json::array({1, 3}), json::array({1, -1})));
  EXPECT_FALSE(BinaryManager::CompareSingleAttr("list_int", json::array({1, 3}), json::array({1, 2})));
}

TEST(AscBinaryMatchUT, compare_single_attr_list_float) {
  EXPECT_TRUE(
      BinaryManager::CompareSingleAttr("list_float", json::array({1.0f, 2.0f}), json::array({1.0f + 1e-8f, 2.0f})));
  EXPECT_FALSE(BinaryManager::CompareSingleAttr("list_float", json::array({1.0f, 2.0f}), json::array({1.0f, 3.0f})));
  EXPECT_FALSE(BinaryManager::CompareSingleAttr("list_float", json::array({1.0f}), json::array({1.0f, 2.0f})));
  EXPECT_FALSE(BinaryManager::CompareSingleAttr("list_float", json("bad"), json::array({1.0f})));
}

TEST(AscBinaryMatchUT, compare_single_attr_list_bool_and_string) {
  EXPECT_TRUE(BinaryManager::CompareSingleAttr("list_bool", json::array({true, false}), json::array({true, false})));
  EXPECT_FALSE(BinaryManager::CompareSingleAttr("list_bool", json::array({true, false}), json::array({false, false})));
  EXPECT_FALSE(BinaryManager::CompareSingleAttr("list_bool", json::array({true}), json::array({true, false})));
  EXPECT_TRUE(BinaryManager::CompareSingleAttr("list_string", json::array({"a", "b"}), json::array({"a", "b"})));
  EXPECT_FALSE(BinaryManager::CompareSingleAttr("list_string", json::array({"a", "b"}), json::array({"a", "c"})));
  EXPECT_FALSE(BinaryManager::CompareSingleAttr("list_string", json::array({"a"}), json::array({"a", "b"})));
  EXPECT_FALSE(BinaryManager::CompareSingleAttr("list_string", json("bad"), json::array({"a"})));
}

TEST(AscBinaryMatchUT, compare_single_attr_list_list_int) {
  EXPECT_TRUE(BinaryManager::CompareSingleAttr("list_list_int", json::array({json::array({1, 2})}),
                                               json::array({json::array({1, -1})})));
}

TEST(AscBinaryMatchUT, compare_single_attr_unknown_dtype) {
  EXPECT_FALSE(BinaryManager::CompareSingleAttr("unknown", json(1), json(1)));
}

TEST(AscBinaryMatchUT, match_single_attr_op_without_dtype) {
  EXPECT_FALSE(BinaryManager::MatchSingleAttr(json::object(), json::object()));
}

TEST(AscBinaryMatchUT, match_single_attr_bin_without_dtype) {
  json opAttr;
  opAttr[DTYPE] = "int";
  EXPECT_FALSE(BinaryManager::MatchSingleAttr(opAttr, json::object()));
}

TEST(AscBinaryMatchUT, match_single_attr_bad_dtype_type) {
  json opAttr;
  json binAttr;
  opAttr[DTYPE] = 1;
  binAttr[DTYPE] = 1;
  EXPECT_FALSE(BinaryManager::MatchSingleAttr(opAttr, binAttr));
}

TEST(AscBinaryMatchUT, match_single_attr_dtype_mismatch) {
  json opAttr;
  json binAttr;
  opAttr[DTYPE] = "int";
  binAttr[DTYPE] = "float";
  EXPECT_FALSE(BinaryManager::MatchSingleAttr(opAttr, binAttr));
}

TEST(AscBinaryMatchUT, match_single_attr_non_float_dtype) {
  json opAttr;
  json binAttr;
  opAttr[DTYPE] = "int";
  binAttr[DTYPE] = "int";
  EXPECT_TRUE(BinaryManager::MatchSingleAttr(opAttr, binAttr));
}

TEST(AscBinaryMatchUT, match_single_attr_float_bin_value_null) {
  json opAttr;
  json binAttr;
  opAttr[DTYPE] = FLOAT;
  binAttr[DTYPE] = FLOAT;
  binAttr[VALUE] = nullptr;
  EXPECT_TRUE(BinaryManager::MatchSingleAttr(opAttr, binAttr));
}

TEST(AscBinaryMatchUT, match_single_attr_float_op_value_null) {
  json opAttr;
  json binAttr;
  opAttr[DTYPE] = FLOAT;
  binAttr[DTYPE] = FLOAT;
  binAttr[VALUE] = 1.0f;
  opAttr[VALUE] = nullptr;
  EXPECT_FALSE(BinaryManager::MatchSingleAttr(opAttr, binAttr));
}

TEST(AscBinaryMatchUT, match_single_attr_float_value_compare) {
  json opAttr;
  json binAttr;
  opAttr[DTYPE] = FLOAT;
  binAttr[DTYPE] = FLOAT;
  opAttr[VALUE] = 1.0f;
  binAttr[VALUE] = 1.0f;
  EXPECT_TRUE(BinaryManager::MatchSingleAttr(opAttr, binAttr));
  binAttr[VALUE] = 2.0f;
  EXPECT_FALSE(BinaryManager::MatchSingleAttr(opAttr, binAttr));
}

}  // namespace fusion
}  // namespace te
