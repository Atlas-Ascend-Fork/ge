/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include <unistd.h>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include "Python_stub.h"
#include "common/tbe_op_info_cache.h"
#include "graph/compute_graph.h"
#include "graph/utils/attr_utils.h"
#include "te_llt_utils.h"

#define private public
#include "binary/binary_manager.h"
#include "binary/generate_simple_key.h"
#include "binary/shape_generalization.h"
#include "common/te_config_info.h"
#include "compile/opcompiler_fusion_manager.h"
#include "python_adapter/python_adapter_manager.h"
#undef private
#undef public

namespace te {
namespace fusion {
namespace {

using nlohmann::json;

json MakeSingleRange(int64_t low, int64_t high) {
  return json::array({json::array({low, high})});
}

std::vector<std::string> g_binaryDispatches;

PyObject *RecordBinaryDispatch(PyObject *obj, const char *name, const char *format, ...) {
  if (std::string(name) != "dispatch_binary_single_op_compile_task" || std::string(format) != "s") {
    return nullptr;
  }
  va_list args;
  va_start(args, format);
  g_binaryDispatches.emplace_back(va_arg(args, const char *));
  va_end(args);
  return PyObject_CallMethod_Stub(obj, name, format, g_binaryDispatches.back().c_str());
}

OpBuildTaskPtr MakeBinaryDispatchTask(const ge::NodePtr &node) {
  auto task = std::make_shared<OpBuildTask>();
  task->opNodes = {node.get()};
  task->outNode = node->GetOpDesc();
  task->graphId = 17;
  task->taskId = 23;
  task->isBuildBinarySingleOp = true;
  task->pre_task = "prepare";
  task->post_task = "collect";
  auto &support = task->generalizedJson["supportInfo"];
  support["inputs"] = json::array({{{"name", "x"}, {"dtype", "float16"}, {"format", "ND"}}});
  support["outputs"] = json::array({{{"name", "y"}, {"dtype", "float16"}, {"format", "ND"}}});
  support["attrs"] = json::array();
  support["int64Mode"] = false;
  support["optionalInputMode"] = "gen_placeholder";
  support["dynamicParamMode"] = "unfolded";
  return task;
}

void ReleaseBinaryDispatchLock(const std::string &metaPath, const std::string &kernel) {
  auto &locks = TeFusionManager::GetInstance()->lockFpHandle_;
  auto lock = locks.find(kernel);
  if (lock != locks.end()) {
    std::fclose(lock->second);
    locks.erase(lock);
  }
  std::remove((metaPath + "/" + kernel + ".lock").c_str());
}

void ExpectSingleBinaryDispatch(const OpBuildTaskPtr &task) {
  ASSERT_EQ(g_binaryDispatches.size(), 1U);
  const auto sent = json::parse(g_binaryDispatches.front());
  const auto &support = task->generalizedJson.at("supportInfo");
  EXPECT_EQ(sent.at("kernel_name"), "st_binary_relu");
  EXPECT_EQ(sent.at("task_id"), task->taskId);
  EXPECT_EQ(sent.at("inputs"), support.at("inputs"));
  EXPECT_EQ(sent.at("outputs"), support.at("outputs"));
  EXPECT_EQ(sent.at("optional_input_mode"), support.at("optionalInputMode"));
  EXPECT_EQ(sent.at("dynamic_param_mode"), support.at("dynamicParamMode"));
  EXPECT_EQ(sent.at("pre_task"), task->pre_task);
  EXPECT_EQ(sent.at("post_task"), task->post_task);
}

}  // namespace

// 同一动态算子连续发起两次构建时，Python 只收到一次去除内核后缀的派发请求。
TEST(AscBinaryMatchST, duplicate_binary_build_shares_dispatch_and_preserves_options) {
  auto graph = std::make_shared<ge::ComputeGraph>("binary_dispatch");
  auto node = graph->AddNode(std::make_shared<ge::OpDesc>("st_binary_relu", "Relu"));
  ASSERT_NE(node, nullptr);
  auto info = std::make_shared<TbeOpInfo>(node->GetName(), "impl", "Relu", "AiCore");
  info->SetNode(node);
  info->SetIsUnknownShape(true);
  auto task = MakeBinaryDispatchTask(node);

  InitPyHandleStub();
  auto &adapter = PythonAdapterManager::Instance();
  const bool initialized = adapter.isInit_;
  ASSERT_TRUE(adapter.Initialize());
  char dir[] = "/tmp/asc_binary_st_XXXXXX";
  ASSERT_NE(mkdtemp(dir), nullptr);
  auto &metaPath = TeConfigInfo::Instance().kernelMetaParentDir_;
  const auto savedPath = metaPath;
  metaPath = dir;
  const auto savedL1 = PythonApiCall::Instance().GetL1SpaceSize();
  TbeOpInfoCache::Instance().UpdateTbeOpInfo(node->GetName(), info);
  auto &call = HandleManager::Instance().TE_PyObject_CallMethod_SizeT;
  const auto savedCall = call;
  g_binaryDispatches.clear();
  call = RecordBinaryDispatch;

  TeFusionManager manager;
  EXPECT_FALSE(manager.BuildBinarySingleOp(task));
  EXPECT_TRUE(g_binaryDispatches.empty());
  const std::string kernel = "st_binary_relu__kernel0";
  task->generalizedJson["kernelName"] = kernel;
  auto next = std::make_shared<OpBuildTask>(*task);
  next->taskId++;
  EXPECT_TRUE(manager.BuildBinarySingleOp(task));
  EXPECT_TRUE(manager.BuildBinarySingleOp(next));

  call = savedCall;
  ReleaseBinaryDispatchLock(metaPath, kernel);
  EXPECT_EQ(rmdir(dir), 0);
  metaPath = savedPath;
  PythonApiCall::Instance().SetL1SpaceSize(savedL1);
  TbeOpInfoCache::Instance().FinalizeSessionInfo(node->GetName());
  if (!initialized) {
    EXPECT_TRUE(adapter.Finalize());
  }

  EXPECT_EQ(task->status, OP_TASK_STATUS::OP_TASK_PENDING);
  EXPECT_EQ(next->status, OP_TASK_STATUS::OP_TASK_PENDING);
  EXPECT_EQ(task->kernel, kernel);
  EXPECT_EQ(task->pTbeOpInfo, info);
  const std::vector<OpBuildTaskPtr> pending = {task, next};
  EXPECT_EQ(manager.opKernelMap_.at(kernel).second, pending);
  ExpectSingleBinaryDispatch(task);
}

TEST(AscBinaryMatchST, single_op_reuse_obeys_shape_and_jit_override) {
  auto graph = std::make_shared<ge::ComputeGraph>("binary_reuse");
  auto desc = std::make_shared<ge::OpDesc>("st_reuse_relu", "Relu");
  ge::GeTensorDesc tensor(ge::GeShape({-1, -1}), ge::FORMAT_ND, ge::DT_FLOAT16);
  tensor.SetShapeRange({{0, -1}, {1, -1}});
  desc->AddInputDesc(tensor);
  desc->AddOutputDesc(tensor);
  auto node = graph->AddNode(desc);
  ASSERT_NE(node, nullptr);
  auto task = std::make_shared<OpBuildTask>();
  task->opNodes = {node.get()};
  task->outNode = desc;
  EXPECT_TRUE(BinaryManager::IsSpecShapeAndRange(task));
  desc->MutableOutputDesc(0)->SetShapeRange({{0, -1}, {1, 64}});
  EXPECT_FALSE(BinaryManager::IsSpecShapeAndRange(task));
  desc->MutableOutputDesc(0)->SetShape(ge::GeShape({-2}));
  EXPECT_TRUE(BinaryManager::IsSpecShapeAndRange(task));
  desc->MutableInputDesc(0)->SetShape(ge::GeShape({-1, 16}));
  EXPECT_FALSE(BinaryManager::IsSpecShapeAndRange(task));

  auto &manager = BinaryManager::Instance();
  EXPECT_FALSE(BinaryManager::IsDynamicNodes(task));
  auto info = std::make_shared<TbeOpInfo>(node->GetName(), "impl", "Relu", "AiCore");
  info->SetOriSingleOpSceneFlag(true);
  info->SetIsUnknownShape(false);
  info->SetOpJitCompile(JitCompileType::STATIC_BINARY_DYNAMIC_BINARY);
  TbeOpInfoCache::Instance().UpdateTbeOpInfo(node->GetName(), info);
  EXPECT_FALSE(manager.CheckJitCompileForBinReuse(task));
  info->SetIsUnknownShape(true);
  EXPECT_TRUE(manager.CheckJitCompileForBinReuse(task));
  ge::AttrUtils::SetBool(desc, "op_jit_compile", true);
  EXPECT_FALSE(manager.CheckJitCompileForBinReuse(task));
  ge::AttrUtils::SetBool(desc, "op_jit_compile", false);
  EXPECT_TRUE(manager.CheckJitCompileForBinReuse(task));
  TbeOpInfoCache::Instance().FinalizeSessionInfo(node->GetName());
}

TEST(AscBinaryMatchST, missing_binary_attributes_are_distinct_from_malformed_attributes) {
  const json noAttrs = json::object();
  const json emptyAttrs = {{"attrs", json::array()}};
  EXPECT_TRUE(BinaryManager::MatchSingleOpAttrs(noAttrs, noAttrs));
  EXPECT_FALSE(BinaryManager::MatchSingleOpAttrs(noAttrs, emptyAttrs));
  EXPECT_FALSE(BinaryManager::MatchSingleOpAttrs(emptyAttrs, {{"attrs", json::object()}}));
  EXPECT_TRUE(BinaryManager::MatchSingleOpAttrs(emptyAttrs, emptyAttrs));
}

TEST(AscBinaryMatchST, generalized_constant_range_does_not_encode_a_fixed_value) {
  TbeOpTensor tensor("x", {1}, "float32", "ND");
  tensor.SetConstValueNone(true);
  tensor.SetConstValueRange(TbeAttrValue("x", std::vector<float>{1.0f, 3.0f}));
  json dynamicInfo = json::object();
  ShapeGeneralization::SetBinaryConstValue(tensor, dynamicInfo);
  EXPECT_FALSE(dynamicInfo.contains(CONST_VALUE));
  EXPECT_EQ(dynamicInfo.at(CONST_VALUE_RANGE).at("value"), json::array({1.0f, 3.0f}));
}

TEST(AscBinaryMatchST, compatible_key_preserves_optional_slot_and_dynamic_input_count) {
  auto binary = std::make_shared<BinaryInfoBase>();
  const json config = json::parse(R"({"simplifiedKeyMode":1,"dynamicParamMode":"unfolded",
    "params":{"inputs":[null,[{}]],"outputs":[{}]},"binaryList":[]})");
  ASSERT_TRUE(binary->ProcessSingleOpBinaryInfo("Concat", config));
  GenerateSimpleKey key("Concat", SimpleKeyModeType::COMPATIBLE_MODE, "default", "false", true);
  key.SetBinaryInfoPtr(binary);
  const TbeOpTensor x("x", {-1}, "float32", "ND");
  const std::vector<TbeOpParam> inputs = {TbeOpParam(TT_OPT, {}), TbeOpParam(TT_DYN, {x, x})};
  std::string encoded;
  ASSERT_TRUE(key.GenerateInOutPut(inputs, INPUTS, encoded));
  EXPECT_EQ(encoded, "/,/0,2,2");
}

TEST(AscBinaryMatchST, match_range_bin_without_key_support_all) {
  json opValue;
  json binValue;
  opValue[RANGE] = MakeSingleRange(1, 8);
  EXPECT_TRUE(BinaryManager::MatchRangeOriRange(RANGE, opValue, binValue));
}

TEST(AscBinaryMatchST, match_range_op_without_key_not_supported) {
  json opValue;
  json binValue;
  binValue[RANGE] = MakeSingleRange(1, 8);
  EXPECT_FALSE(BinaryManager::MatchRangeOriRange(RANGE, opValue, binValue));
}

TEST(AscBinaryMatchST, match_range_bin_invalid_format) {
  json opValue;
  json binValue;
  opValue[RANGE] = MakeSingleRange(1, 8);
  binValue[RANGE] = json::array({json::array({1})});
  EXPECT_FALSE(BinaryManager::MatchRangeOriRange(RANGE, opValue, binValue));
}

TEST(AscBinaryMatchST, match_range_op_invalid_format) {
  json opValue;
  json binValue;
  binValue[RANGE] = MakeSingleRange(1, 8);
  opValue[RANGE] = json::object({{"low", 1}, {"high", 8}});
  EXPECT_FALSE(BinaryManager::MatchRangeOriRange(RANGE, opValue, binValue));
}

TEST(AscBinaryMatchST, match_range_op_inside_bin_range) {
  json opValue;
  json binValue;
  binValue[RANGE] = json::array({json::array({1, 8}), json::array({16, 32})});
  opValue[RANGE] = MakeSingleRange(2, 7);
  EXPECT_TRUE(BinaryManager::MatchRangeOriRange(RANGE, opValue, binValue));
}

TEST(AscBinaryMatchST, match_range_op_outside_bin_range) {
  json opValue;
  json binValue;
  binValue[RANGE] = MakeSingleRange(1, 8);
  opValue[RANGE] = MakeSingleRange(2, 16);
  EXPECT_FALSE(BinaryManager::MatchRangeOriRange(RANGE, opValue, binValue));
}

TEST(AscBinaryMatchST, match_range_unlimited_is_expanded) {
  json opValue;
  json binValue;
  binValue[RANGE] = MakeSingleRange(0, -1);
  opValue[RANGE] = MakeSingleRange(std::numeric_limits<int64_t>::min(), std::numeric_limits<int64_t>::max());
  EXPECT_TRUE(BinaryManager::MatchRangeOriRange(RANGE, opValue, binValue));
}

TEST(AscBinaryMatchST, get_const_value_key_not_exist) {
  json constJson;
  constJson["other"] = 1;
  std::string dtype = "origin";
  json valueJson = json::array({1});
  BinaryManager::GetConstValue(CONST_VALUE, dtype, valueJson, constJson);
  EXPECT_EQ(dtype, "origin");
  EXPECT_EQ(valueJson, json::array({1}));
}

TEST(AscBinaryMatchST, get_const_value_normal) {
  json constJson;
  constJson[CONST_VALUE] = {{DTYPE, "int32"}, {CONST_VALUE, 5}};
  std::string dtype;
  json valueJson;
  BinaryManager::GetConstValue(CONST_VALUE, dtype, valueJson, constJson);
  EXPECT_EQ(dtype, "int32");
  EXPECT_EQ(valueJson, json(5));
}

TEST(AscBinaryMatchST, get_const_value_bad_dtype_type) {
  json constJson;
  constJson[CONST_VALUE] = {{DTYPE, 123}, {CONST_VALUE, 5}};
  std::string dtype = "origin";
  json valueJson;
  BinaryManager::GetConstValue(CONST_VALUE, dtype, valueJson, constJson);
  EXPECT_EQ(dtype, "origin");
  EXPECT_TRUE(valueJson.is_null());
}

TEST(AscBinaryMatchST, get_const_value_missing_fields) {
  json constJson;
  constJson[CONST_VALUE] = json::object();
  std::string dtype = "origin";
  json valueJson;
  BinaryManager::GetConstValue(CONST_VALUE, dtype, valueJson, constJson);
  EXPECT_EQ(dtype, "origin");
  EXPECT_TRUE(valueJson.is_null());
}

TEST(AscBinaryMatchST, match_const_value_empty_json) {
  EXPECT_TRUE(BinaryManager::MatchConstValue(json()));
}

TEST(AscBinaryMatchST, match_const_value_with_const_value) {
  json binValue;
  binValue[CONST_VALUE] = {{DTYPE, "int32"}, {CONST_VALUE, 5}};
  EXPECT_FALSE(BinaryManager::MatchConstValue(binValue));
}

TEST(AscBinaryMatchST, match_const_value_with_const_value_range) {
  json binValue;
  binValue[CONST_VALUE_RANGE] = {{DTYPE, "int32"}, {CONST_VALUE_RANGE, {{1, 5}}}};
  EXPECT_FALSE(BinaryManager::MatchConstValue(binValue));
}

TEST(AscBinaryMatchST, match_l1_params_all_default) {
  EXPECT_TRUE(BinaryManager::MatchL1Params(json(), json()));
}

TEST(AscBinaryMatchST, match_l1_params_mismatch) {
  json binValue;
  json opValue;
  binValue[L1_ADDR_OFFSET] = 1;
  opValue[L1_ADDR_OFFSET] = 2;
  EXPECT_FALSE(BinaryManager::MatchL1Params(binValue, opValue));
}

TEST(AscBinaryMatchST, match_l1_params_match) {
  json binValue;
  binValue[L1_ADDR_OFFSET] = 1;
  binValue[USE_L1_WORKSPACE] = 2;
  binValue[L1_ADDR_FLAG] = 1;
  binValue[L1_FUSION_TYPE] = 0;
  binValue[L1_WORKSPACE_SIZE] = 1024;
  binValue[L1_VALID_SIZE] = 512;
  EXPECT_TRUE(BinaryManager::MatchL1Params(binValue, binValue));
}

TEST(AscBinaryMatchST, match_non_range_params_empty) {
  EXPECT_TRUE(BinaryManager::MatchNonRangeParams(json(), json()));
}

TEST(AscBinaryMatchST, match_non_range_params_ori_format_mismatch) {
  json binValue;
  json opValue;
  binValue[ORI_FORMAT] = "NCHW";
  opValue[ORI_FORMAT] = "NHWC";
  EXPECT_FALSE(BinaryManager::MatchNonRangeParams(binValue, opValue));
}

TEST(AscBinaryMatchST, match_non_range_params_ori_shape_wildcard) {
  json binValue;
  binValue[ORI_SHAPE] = json::array({-2});
  EXPECT_TRUE(BinaryManager::MatchNonRangeParams(binValue, json()));
}

TEST(AscBinaryMatchST, match_non_range_params_ori_shape_mismatch) {
  json binValue;
  binValue[ORI_SHAPE] = json::array({1, 2});
  EXPECT_FALSE(BinaryManager::MatchNonRangeParams(binValue, json()));
}

TEST(AscBinaryMatchST, match_non_range_params_ori_shape_partial_dynamic) {
  json binValue;
  json opValue;
  binValue[ORI_SHAPE] = json::array({1, -1});
  opValue[ORI_SHAPE] = json::array({1, 3});
  EXPECT_TRUE(BinaryManager::MatchNonRangeParams(binValue, opValue));
}

TEST(AscBinaryMatchST, match_non_range_params_addr_type_mismatch) {
  json binValue;
  json opValue;
  binValue[ADDR_TYPE] = 1;
  opValue[ADDR_TYPE] = 2;
  EXPECT_FALSE(BinaryManager::MatchNonRangeParams(binValue, opValue));
}

TEST(AscBinaryMatchST, match_single_input_output_empty) {
  std::vector<uint32_t> optional;
  EXPECT_TRUE(BinaryManager::MatchSingleInputOutput(json(), json(), optional, 0));
}

TEST(AscBinaryMatchST, match_single_input_output_const_value_reject) {
  json binValue;
  binValue[CONST_VALUE] = {{DTYPE, "int32"}, {CONST_VALUE, 5}};
  std::vector<uint32_t> optional;
  EXPECT_FALSE(BinaryManager::MatchSingleInputOutput(json(), binValue, optional, 0));
}

TEST(AscBinaryMatchST, match_single_input_output_optional_dtype_mismatch) {
  json opValue;
  json binValue;
  binValue[DTYPE] = "float16";
  opValue[DTYPE] = "float32";
  std::vector<uint32_t> optional = {0};
  EXPECT_FALSE(BinaryManager::MatchSingleInputOutput(opValue, binValue, optional, 0));
}

TEST(AscBinaryMatchST, match_inputs_outputs_both_missing) {
  EXPECT_TRUE(BinaryManager::MatchInputsOutputs(INPUTS, json(), json(), {}));
}

TEST(AscBinaryMatchST, match_inputs_outputs_one_missing) {
  json opValue;
  opValue[INPUTS] = json::array();
  EXPECT_FALSE(BinaryManager::MatchInputsOutputs(INPUTS, opValue, json(), {}));
}

TEST(AscBinaryMatchST, match_inputs_outputs_not_array) {
  json opValue;
  json binValue;
  opValue[INPUTS] = json::object();
  binValue[INPUTS] = json::array();
  EXPECT_FALSE(BinaryManager::MatchInputsOutputs(INPUTS, opValue, binValue, {}));
}

TEST(AscBinaryMatchST, match_inputs_outputs_size_mismatch) {
  json opValue;
  json binValue;
  opValue[INPUTS] = json::array({json::object()});
  binValue[INPUTS] = json::array();
  EXPECT_FALSE(BinaryManager::MatchInputsOutputs(INPUTS, opValue, binValue, {}));
}

TEST(AscBinaryMatchST, match_inputs_outputs_normal_match) {
  json opValue;
  json binValue;
  opValue[INPUTS] = json::array({json::object()});
  binValue[INPUTS] = json::array({json::object()});
  EXPECT_TRUE(BinaryManager::MatchInputsOutputs(INPUTS, opValue, binValue, {}));
}

TEST(AscBinaryMatchST, match_inputs_outputs_bin_null_with_op_value) {
  json opValue;
  json binValue;
  opValue[INPUTS] = json::array({json::object()});
  binValue[INPUTS] = json::array({json()});
  EXPECT_FALSE(BinaryManager::MatchInputsOutputs(INPUTS, opValue, binValue, {}));
}

TEST(AscBinaryMatchST, match_inputs_outputs_op_null_optional) {
  json opValue;
  json binValue;
  opValue[INPUTS] = json::array({json()});
  binValue[INPUTS] = json::array({json::object()});
  EXPECT_TRUE(BinaryManager::MatchInputsOutputs(INPUTS, opValue, binValue, {0}));
}

TEST(AscBinaryMatchST, compare_single_attr_int) {
  EXPECT_TRUE(BinaryManager::CompareSingleAttr("int", json(5), json(5)));
  EXPECT_FALSE(BinaryManager::CompareSingleAttr("int", json(5), json(6)));
}

TEST(AscBinaryMatchST, compare_single_attr_data_type_wildcard) {
  EXPECT_TRUE(BinaryManager::CompareSingleAttr("data_type", json(2), json(-1)));
}

TEST(AscBinaryMatchST, compare_single_attr_float) {
  EXPECT_TRUE(BinaryManager::CompareSingleAttr(FLOAT, json(1.0f), json(1.0f + 1e-8f)));
  EXPECT_FALSE(BinaryManager::CompareSingleAttr(FLOAT, json(1.0f), json(2.0f)));
}

TEST(AscBinaryMatchST, compare_single_attr_string_and_bool) {
  EXPECT_TRUE(BinaryManager::CompareSingleAttr("string", json("relu"), json("relu")));
  EXPECT_FALSE(BinaryManager::CompareSingleAttr("bool", json(true), json(false)));
}

TEST(AscBinaryMatchST, compare_single_attr_list_int_with_wildcard) {
  EXPECT_TRUE(BinaryManager::CompareSingleAttr("list_int", json::array({1, 3}), json::array({1, -1})));
  EXPECT_FALSE(BinaryManager::CompareSingleAttr("list_int", json::array({1, 3}), json::array({1, 2})));
}

TEST(AscBinaryMatchST, compare_single_attr_list_float) {
  EXPECT_TRUE(
      BinaryManager::CompareSingleAttr("list_float", json::array({1.0f, 2.0f}), json::array({1.0f + 1e-8f, 2.0f})));
  EXPECT_FALSE(BinaryManager::CompareSingleAttr("list_float", json::array({1.0f, 2.0f}), json::array({1.0f, 3.0f})));
  EXPECT_FALSE(BinaryManager::CompareSingleAttr("list_float", json::array({1.0f}), json::array({1.0f, 2.0f})));
  EXPECT_FALSE(BinaryManager::CompareSingleAttr("list_float", json("bad"), json::array({1.0f})));
}

TEST(AscBinaryMatchST, compare_single_attr_list_bool_and_string) {
  EXPECT_TRUE(BinaryManager::CompareSingleAttr("list_bool", json::array({true, false}), json::array({true, false})));
  EXPECT_FALSE(BinaryManager::CompareSingleAttr("list_bool", json::array({true, false}), json::array({false, false})));
  EXPECT_FALSE(BinaryManager::CompareSingleAttr("list_bool", json::array({true}), json::array({true, false})));
  EXPECT_TRUE(BinaryManager::CompareSingleAttr("list_string", json::array({"a", "b"}), json::array({"a", "b"})));
  EXPECT_FALSE(BinaryManager::CompareSingleAttr("list_string", json::array({"a", "b"}), json::array({"a", "c"})));
  EXPECT_FALSE(BinaryManager::CompareSingleAttr("list_string", json::array({"a"}), json::array({"a", "b"})));
  EXPECT_FALSE(BinaryManager::CompareSingleAttr("list_string", json("bad"), json::array({"a"})));
}

TEST(AscBinaryMatchST, compare_single_attr_list_list_int) {
  EXPECT_TRUE(BinaryManager::CompareSingleAttr("list_list_int", json::array({json::array({1, 2})}),
                                               json::array({json::array({1, -1})})));
}

TEST(AscBinaryMatchST, compare_single_attr_unknown_dtype) {
  EXPECT_FALSE(BinaryManager::CompareSingleAttr("unknown", json(1), json(1)));
}

TEST(AscBinaryMatchST, match_single_attr_op_without_dtype) {
  EXPECT_FALSE(BinaryManager::MatchSingleAttr(json::object(), json::object()));
}

TEST(AscBinaryMatchST, match_single_attr_bin_without_dtype) {
  json opAttr;
  opAttr[DTYPE] = "int";
  EXPECT_FALSE(BinaryManager::MatchSingleAttr(opAttr, json::object()));
}

TEST(AscBinaryMatchST, match_single_attr_bad_dtype_type) {
  json opAttr;
  json binAttr;
  opAttr[DTYPE] = 1;
  binAttr[DTYPE] = 1;
  EXPECT_FALSE(BinaryManager::MatchSingleAttr(opAttr, binAttr));
}

TEST(AscBinaryMatchST, match_single_attr_dtype_mismatch) {
  json opAttr;
  json binAttr;
  opAttr[DTYPE] = "int";
  binAttr[DTYPE] = "float";
  EXPECT_FALSE(BinaryManager::MatchSingleAttr(opAttr, binAttr));
}

TEST(AscBinaryMatchST, match_single_attr_non_float_dtype) {
  json opAttr;
  json binAttr;
  opAttr[DTYPE] = "int";
  binAttr[DTYPE] = "int";
  EXPECT_TRUE(BinaryManager::MatchSingleAttr(opAttr, binAttr));
}

TEST(AscBinaryMatchST, match_single_attr_float_bin_value_null) {
  json opAttr;
  json binAttr;
  opAttr[DTYPE] = FLOAT;
  binAttr[DTYPE] = FLOAT;
  binAttr[VALUE] = nullptr;
  EXPECT_TRUE(BinaryManager::MatchSingleAttr(opAttr, binAttr));
}

TEST(AscBinaryMatchST, match_single_attr_float_op_value_null) {
  json opAttr;
  json binAttr;
  opAttr[DTYPE] = FLOAT;
  binAttr[DTYPE] = FLOAT;
  binAttr[VALUE] = 1.0f;
  opAttr[VALUE] = nullptr;
  EXPECT_FALSE(BinaryManager::MatchSingleAttr(opAttr, binAttr));
}

TEST(AscBinaryMatchST, match_single_attr_float_value_compare) {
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
