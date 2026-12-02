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

#define protected public
#define private public

#include "common/fe_utils.h"
#include "common/format/axis_name_util.h"
#include "common/format/axis_util.h"
#include "common/format/range_axis_util.h"
#undef private
#undef protected

using namespace std;
using namespace fe;
using namespace ge;

class axis_name_util_stest : public testing::Test {
 protected:
  void SetUp() {}

  void TearDown() {}
  // AUTO GEN PLEASE DO NOT MODIFY IT
};

TEST_F(axis_name_util_stest, get_NDHWC_reshape_type) {
  ge::Format format = ge::FORMAT_NDHWC;
  std::vector<vector<int64_t>> axis_values = {
      {0},       {1},       {2},       {3},          {-4},         {-3},         {-2},
      {-1},      {0, 1},    {0, 2},    {0, 3},       {1, 2},       {1, 3},       {2, 3},
      {-4, -3},  {-4, -2},  {-4, -1},  {-3, -2},     {-3, -1},     {-2, -1},     {0, 1, 2},
      {0, 1, 3}, {0, 2, 3}, {1, 2, 3}, {-4, -3, -2}, {-4, -3, -1}, {-4, -2, -1}, {-3, -2, -1}};
  std::vector<string> reshape_types = {"DHWC", "NHWC", "NDWC", "NDHC", "NHWC", "NDWC", "NDHC", "NDHW", "HWC", "DWC",
                                       "DHC",  "NWC",  "NHC",  "NDC",  "NWC",  "NHC",  "NHW",  "NDC",  "NDW", "NDH",
                                       "WC",   "HC",   "DC",   "NC",   "NC",   "NW",   "NH",   "ND"};
  for (size_t i = 0; i < axis_values.size(); i++) {
    string reshape_type = AxisNameUtil::GetReshapeType(format, axis_values[i]);
    EXPECT_EQ(reshape_type, reshape_types[i]);
  }
}

TEST_F(axis_name_util_stest, get_NCDHW_reshape_type) {
  ge::Format format = ge::FORMAT_NCDHW;
  std::vector<vector<int64_t>> axis_values = {
      {0},       {1},       {2},       {3},          {-4},         {-3},         {-2},
      {-1},      {0, 1},    {0, 2},    {0, 3},       {1, 2},       {1, 3},       {2, 3},
      {-4, -3},  {-4, -2},  {-4, -1},  {-3, -2},     {-3, -1},     {-2, -1},     {0, 1, 2},
      {0, 1, 3}, {0, 2, 3}, {1, 2, 3}, {-4, -3, -2}, {-4, -3, -1}, {-4, -2, -1}, {-3, -2, -1}};
  std::vector<string> reshape_types = {"CDHW", "NDHW", "NCHW", "NCDW", "NDHW", "NCHW", "NCDW", "NCDH", "DHW", "CHW",
                                       "CDW",  "NHW",  "NDW",  "NCW",  "NHW",  "NDW",  "NDH",  "NCW",  "NCH", "NCD",
                                       "HW",   "DW",   "CW",   "NW",   "NW",   "NH",   "ND",   "NC"};
  for (size_t i = 0; i < axis_values.size(); i++) {
    string reshape_type = AxisNameUtil::GetReshapeType(format, axis_values[i]);
    EXPECT_EQ(reshape_type, reshape_types[i]);
  }
}

TEST_F(axis_name_util_stest, get_DHWCN_reshape_type) {
  ge::Format format = ge::FORMAT_DHWCN;
  std::vector<vector<int64_t>> axis_values = {
      {0},       {1},       {2},       {3},          {-4},         {-3},         {-2},
      {-1},      {0, 1},    {0, 2},    {0, 3},       {1, 2},       {1, 3},       {2, 3},
      {-4, -3},  {-4, -2},  {-4, -1},  {-3, -2},     {-3, -1},     {-2, -1},     {0, 1, 2},
      {0, 1, 3}, {0, 2, 3}, {1, 2, 3}, {-4, -3, -2}, {-4, -3, -1}, {-4, -2, -1}, {-3, -2, -1}};
  std::vector<string> reshape_types = {"HWCN", "DWCN", "DHCN", "DHWN", "DWCN", "DHCN", "DHWN", "DHWC", "WCN", "HCN",
                                       "HWN",  "DCN",  "DWN",  "DHN",  "DCN",  "DWN",  "DWC",  "DHN",  "DHC", "DHW",
                                       "CN",   "WN",   "HN",   "DN",   "DN",   "DC",   "DW",   "DH"};
  for (size_t i = 0; i < axis_values.size(); i++) {
    string reshape_type = AxisNameUtil::GetReshapeType(format, axis_values[i]);
    EXPECT_EQ(reshape_type, reshape_types[i]);
  }
}

TEST_F(axis_name_util_stest, get_DHWNC_reshape_type) {
  ge::Format format = ge::FORMAT_DHWNC;
  std::vector<vector<int64_t>> axis_values = {
      {0},       {1},       {2},       {3},          {-4},         {-3},         {-2},
      {-1},      {0, 1},    {0, 2},    {0, 3},       {1, 2},       {1, 3},       {2, 3},
      {-4, -3},  {-4, -2},  {-4, -1},  {-3, -2},     {-3, -1},     {-2, -1},     {0, 1, 2},
      {0, 1, 3}, {0, 2, 3}, {1, 2, 3}, {-4, -3, -2}, {-4, -3, -1}, {-4, -2, -1}, {-3, -2, -1}};
  std::vector<string> reshape_types = {"HWNC", "DWNC", "DHNC", "DHWC", "DWNC", "DHNC", "DHWC", "DHWN", "WNC", "HNC",
                                       "HWC",  "DNC",  "DWC",  "DHC",  "DNC",  "DWC",  "DWN",  "DHC",  "DHN", "DHW",
                                       "NC",   "WC",   "HC",   "DC",   "DC",   "DN",   "DW",   "DH"};
  for (size_t i = 0; i < axis_values.size(); i++) {
    string reshape_type = AxisNameUtil::GetReshapeType(format, axis_values[i]);
    EXPECT_EQ(reshape_type, reshape_types[i]);
  }
}

Status GetNDHWCAxisExceptNameStub(std::vector<int64_t> &axis_values, std::vector<std::string> &axis_name) {
  return fe::SUCCESS;
}
std::map<ge::Format, GetAxisNameByAxisValueInfoPtr> get_axis_name_except_func_map_stub = {
    {ge::FORMAT_NDHWC, std::make_shared<GetAxisNameByAxisValueInfo>(GetNDHWCAxisExceptNameStub)}};

TEST_F(axis_name_util_stest, GetCHWNAxisName_suc) {
  vector<int64_t> axis_values = {0, 1, 2, 3};
  std::vector<string> axis_name;
  Status ret = AxisNameUtil::GetCHWNAxisName(axis_values, axis_name);
  EXPECT_EQ(ret, fe::SUCCESS);
  std::map<ge::Format, GetAxisNameByAxisValueInfoPtr>::iterator iter_get_axis_func =
      get_axis_name_except_func_map_stub.find(ge::FORMAT_NDHWC);
  AxisNameUtil::GetAxisNames(axis_values, iter_get_axis_func);
}

// axis_util.cc:129 - GetAxisValueByNCHW CheckParams failed
TEST_F(axis_name_util_stest, GetAxisValueByNCHW_param_invalid) {
  vector<int64_t> original_dim_vec = {1, 1, 1};
  vector<int64_t> axis_value(12, 0);
  vector<int64_t> nd_value;
  Status ret = AxisUtil::GetAxisValueByNCHW(original_dim_vec, 1, axis_value, nd_value);
  EXPECT_EQ(ret, fe::FAILED);
}

// axis_util.cc:183 - GetAxisValueByNHWC CheckParams failed
TEST_F(axis_name_util_stest, GetAxisValueByNHWC_param_invalid) {
  vector<int64_t> original_dim_vec = {1, 1, 1};
  vector<int64_t> axis_value(12, 0);
  vector<int64_t> nd_value;
  Status ret = AxisUtil::GetAxisValueByNHWC(original_dim_vec, 1, axis_value, nd_value);
  EXPECT_EQ(ret, fe::FAILED);
}

// axis_util.cc:207 - GetAxisValueByNC1HWC0 CheckParams failed
TEST_F(axis_name_util_stest, GetAxisValueByNC1HWC0_param_invalid) {
  vector<int64_t> original_dim_vec = {1, 1, 1};
  vector<int64_t> axis_value(12, 0);
  vector<int64_t> nd_value;
  Status ret = AxisUtil::GetAxisValueByNC1HWC0(original_dim_vec, 1, axis_value, nd_value);
  EXPECT_EQ(ret, fe::FAILED);
}

// axis_util.cc:241 - GetAxisValueByFz CheckParams failed
TEST_F(axis_name_util_stest, GetAxisValueByFz_param_invalid) {
  vector<int64_t> original_dim_vec = {1, 1, 1};
  vector<int64_t> axis_value(12, 0);
  vector<int64_t> nd_value;
  Status ret = AxisUtil::GetAxisValueByFz(original_dim_vec, 1, axis_value, nd_value);
  EXPECT_EQ(ret, fe::FAILED);
}

// axis_util.cc:293 - GetAxisValueByCHWN CheckParams failed
TEST_F(axis_name_util_stest, GetAxisValueByCHWN_param_invalid) {
  vector<int64_t> original_dim_vec = {1, 1, 1};
  vector<int64_t> axis_value(12, 0);
  vector<int64_t> nd_value;
  Status ret = AxisUtil::GetAxisValueByCHWN(original_dim_vec, 1, axis_value, nd_value);
  EXPECT_EQ(ret, fe::FAILED);
}

// axis_util.cc:318 - GetAxisValueByNDHWC CheckParams failed
TEST_F(axis_name_util_stest, GetAxisValueByNDHWC_param_invalid) {
  vector<int64_t> original_dim_vec = {1, 1, 1, 1};
  vector<int64_t> axis_value(12, 0);
  vector<int64_t> nd_value;
  Status ret = AxisUtil::GetAxisValueByNDHWC(original_dim_vec, 1, axis_value, nd_value);
  EXPECT_EQ(ret, fe::FAILED);
}

// axis_util.cc:345 - GetAxisValueByNCDHW CheckParams failed
TEST_F(axis_name_util_stest, GetAxisValueByNCDHW_param_invalid) {
  vector<int64_t> original_dim_vec = {1, 1, 1, 1};
  vector<int64_t> axis_value(12, 0);
  vector<int64_t> nd_value;
  Status ret = AxisUtil::GetAxisValueByNCDHW(original_dim_vec, 1, axis_value, nd_value);
  EXPECT_EQ(ret, fe::FAILED);
}

// axis_util.cc:372 - GetAxisValueByDHWCN CheckParams failed
TEST_F(axis_name_util_stest, GetAxisValueByDHWCN_param_invalid) {
  vector<int64_t> original_dim_vec = {1, 1, 1, 1};
  vector<int64_t> axis_value(12, 0);
  vector<int64_t> nd_value;
  Status ret = AxisUtil::GetAxisValueByDHWCN(original_dim_vec, 1, axis_value, nd_value);
  EXPECT_EQ(ret, fe::FAILED);
}

// axis_util.cc:399 - GetAxisValueByDHWNC CheckParams failed
TEST_F(axis_name_util_stest, GetAxisValueByDHWNC_param_invalid) {
  vector<int64_t> original_dim_vec = {1, 1, 1, 1};
  vector<int64_t> axis_value(12, 0);
  vector<int64_t> nd_value;
  Status ret = AxisUtil::GetAxisValueByDHWNC(original_dim_vec, 1, axis_value, nd_value);
  EXPECT_EQ(ret, fe::FAILED);
}

// range_axis_util.cc:49 - CheckParamValue c0 is zero
TEST_F(axis_name_util_stest, CheckParamValue_c0_zero) {
  vector<std::pair<int64_t, int64_t>> original_range_vec = {{1, 1}, {1, 1}, {1, 1}, {1, 1}};
  vector<int64_t> original_dim_vec = {1, 1, 1, 1};
  uint32_t c0 = 0;
  vector<std::pair<int64_t, int64_t>> range_value(12);
  Status ret = RangeAxisUtil::CheckParamValue(original_range_vec, original_dim_vec, c0, range_value, DIM_DEFAULT_SIZE);
  EXPECT_EQ(ret, fe::FAILED);
}

// range_axis_util.cc:118 - GetRangeAxisValueByNCHW CheckParamValue failed
TEST_F(axis_name_util_stest, GetRangeAxisValueByNCHW_check_param_failed) {
  vector<std::pair<int64_t, int64_t>> original_range_vec = {{1, 1}, {1, 1}, {1, 1}};
  vector<int64_t> original_dim_vec = {1, 1, 1, 1};
  uint32_t c0 = 1;
  vector<std::pair<int64_t, int64_t>> range_value(12);
  Status ret = RangeAxisUtil::GetRangeAxisValueByNCHW(original_range_vec, original_dim_vec, c0, range_value);
  EXPECT_EQ(ret, fe::FAILED);
}

// range_axis_util.cc:141 - GetRangeAxisValueByNHWC CheckParamValue failed
TEST_F(axis_name_util_stest, GetRangeAxisValueByNHWC_check_param_failed) {
  vector<std::pair<int64_t, int64_t>> original_range_vec = {{1, 1}, {1, 1}, {1, 1}};
  vector<int64_t> original_dim_vec = {1, 1, 1, 1};
  uint32_t c0 = 1;
  vector<std::pair<int64_t, int64_t>> range_value(12);
  Status ret = RangeAxisUtil::GetRangeAxisValueByNHWC(original_range_vec, original_dim_vec, c0, range_value);
  EXPECT_EQ(ret, fe::FAILED);
}

// range_axis_util.cc:161 - GetRangeAxisValueByNC1HWC0 CheckParamValue failed
TEST_F(axis_name_util_stest, GetRangeAxisValueByNC1HWC0_check_param_failed) {
  vector<std::pair<int64_t, int64_t>> original_range_vec = {{1, 1}, {1, 1}, {1, 1}};
  vector<int64_t> original_dim_vec = {1, 1, 1, 1};
  uint32_t c0 = 1;
  vector<std::pair<int64_t, int64_t>> range_value(12);
  Status ret = RangeAxisUtil::GetRangeAxisValueByNC1HWC0(original_range_vec, original_dim_vec, c0, range_value);
  EXPECT_EQ(ret, fe::FAILED);
}

// range_axis_util.cc:194 - GetRangeAxisValueByFz CheckParamValue failed
TEST_F(axis_name_util_stest, GetRangeAxisValueByFz_check_param_failed) {
  vector<std::pair<int64_t, int64_t>> original_range_vec = {{1, 1}, {1, 1}, {1, 1}};
  vector<int64_t> original_dim_vec = {1, 1, 1, 1};
  uint32_t c0 = 1;
  vector<std::pair<int64_t, int64_t>> range_value(12);
  Status ret = RangeAxisUtil::GetRangeAxisValueByFz(original_range_vec, original_dim_vec, c0, range_value);
  EXPECT_EQ(ret, fe::FAILED);
}

// range_axis_util.cc:216 - GetRangeAxisValueByHWCN CheckParamValue failed
TEST_F(axis_name_util_stest, GetRangeAxisValueByHWCN_check_param_failed) {
  vector<std::pair<int64_t, int64_t>> original_range_vec = {{1, 1}, {1, 1}, {1, 1}};
  vector<int64_t> original_dim_vec = {1, 1, 1, 1};
  uint32_t c0 = 1;
  vector<std::pair<int64_t, int64_t>> range_value(12);
  Status ret = RangeAxisUtil::GetRangeAxisValueByHWCN(original_range_vec, original_dim_vec, c0, range_value);
  EXPECT_EQ(ret, fe::FAILED);
}

// range_axis_util.cc:260 - GetRangeAxisValueByNDHWC CheckParamValue failed
TEST_F(axis_name_util_stest, GetRangeAxisValueByNDHWC_check_param_failed) {
  vector<std::pair<int64_t, int64_t>> original_range_vec = {{1, 1}, {1, 1}, {1, 1}, {1, 1}};
  vector<int64_t> original_dim_vec = {1, 1, 1, 1, 1};
  uint32_t c0 = 1;
  vector<std::pair<int64_t, int64_t>> range_value(12);
  Status ret = RangeAxisUtil::GetRangeAxisValueByNDHWC(original_range_vec, original_dim_vec, c0, range_value);
  EXPECT_EQ(ret, fe::FAILED);
}

// range_axis_util.cc:305 - GetRangeAxisValueByDHWCN CheckParamValue failed
TEST_F(axis_name_util_stest, GetRangeAxisValueByDHWCN_check_param_failed) {
  vector<std::pair<int64_t, int64_t>> original_range_vec = {{1, 1}, {1, 1}, {1, 1}, {1, 1}};
  vector<int64_t> original_dim_vec = {1, 1, 1, 1, 1};
  uint32_t c0 = 1;
  vector<std::pair<int64_t, int64_t>> range_value(12);
  Status ret = RangeAxisUtil::GetRangeAxisValueByDHWCN(original_range_vec, original_dim_vec, c0, range_value);
  EXPECT_EQ(ret, fe::FAILED);
}

// range_axis_util.cc:328 - GetRangeAxisValueByDHWNC CheckParamValue failed
TEST_F(axis_name_util_stest, GetRangeAxisValueByDHWNC_check_param_failed) {
  vector<std::pair<int64_t, int64_t>> original_range_vec = {{1, 1}, {1, 1}, {1, 1}, {1, 1}};
  vector<int64_t> original_dim_vec = {1, 1, 1, 1, 1};
  uint32_t c0 = 1;
  vector<std::pair<int64_t, int64_t>> range_value(12);
  Status ret = RangeAxisUtil::GetRangeAxisValueByDHWNC(original_range_vec, original_dim_vec, c0, range_value);
  EXPECT_EQ(ret, fe::FAILED);
}
