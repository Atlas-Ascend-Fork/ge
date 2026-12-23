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

#define private public
#include "binary/binary_manager.h"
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
