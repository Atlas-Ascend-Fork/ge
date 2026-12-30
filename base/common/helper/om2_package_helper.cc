/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <array>
#include <cinttypes>
#include <cerrno>
#include <cstring>
#include <unordered_map>

#include "common/ge_common/string_util.h"
#include "base/err_msg.h"
#include "framework/common/helper/om2_package_helper.h"
#include "framework/common/helper/model_save_helper_factory.h"
#include "common/file_constant_utils/file_constant_utils.h"
#include "common/ge_common/ge_types.h"
#include "common/opskernel/ops_kernel_info_types.h"
#include "framework/common/gert_model_data_serialize.h"
#include "framework/common/gert_model_data_deserialize.h"
#include "framework/om2/model_data/om2_package_contants.h"
#include "framework/common/json_file.h"
#include "framework/om2/model_data/gert_model_data.h"
#include "framework/common/gert_model_data_utils.h"
#include "framework/common/om2_feature_list.h"
#include "framework/common/op/ge_op_utils.h"
#include "common/om2/codegen/om2_codegen.h"
#include "common/om2/codegen/om2_codegen_utils.h"
#include "framework/omg/omg_inner_types.h"
#include "graph/debug/ge_attr_define.h"
#include "graph_metadef/common/plugin/plugin_manager.h"
#include "graph/utils/type_utils.h"
#include "graph/utils/tensor_utils.h"
#include "graph_metadef/graph/utils/file_utils.h"
#include "graph/custom_op_factory.h"
#include "graph/custom_op/args_refresh.h"
#include "graph/custom_op/cast.h"
#include "common/helper/visual_json_converter.h"
#include "graph/ge_context.h"
#include "graph/manager/graph_var_manager.h"
#include "common/op_so_store/op_so_store_utils.h"
#include "framework/common/gert_model_data_repack.h"

namespace ge {
namespace {
constexpr auto kAttrKernelName = "_kernelname";

constexpr size_t kAippDimPartsNum = 6U;
constexpr size_t kAippDimNameIdx = 2U;
constexpr size_t kAippDimSizeIdx = 3U;
constexpr size_t kAippDimDimNumIdx = 4U;
constexpr size_t kAippDimShapeIdx = 5U;
constexpr int32_t kAippDecimalRadix = 10;

struct ModelIoNodes {
  std::map<uint32_t, OpDescPtr> input_ops;
  std::vector<OpDescPtr> output_ops;
  std::vector<OpDescPtr> case_ops;
};

struct ModelMetaExtraInfo {
  JsonFile::json dynamic_output_shape = JsonFile::json::array();
  JsonFile::json dynamic_batch_info = JsonFile::json::array();
  JsonFile::json user_designate_shape_order = JsonFile::json::array();
  int32_t dynamic_type = 0;
};

Status GetDynamicBatchInfo(const OpDescPtr &op_desc, JsonFile::json &batch_info,
                           JsonFile::json &user_designate_shape_order, int32_t &dynamic_type) {
  uint32_t batch_num = 0U;
  if (!AttrUtils::GetInt(op_desc, ATTR_NAME_BATCH_NUM, batch_num)) {
    GELOGI("Not multi-batch Node: %s", op_desc->GetName().c_str());
    return SUCCESS;
  }
  batch_info.clear();

  (void)AttrUtils::GetInt(op_desc, ATTR_DYNAMIC_TYPE, dynamic_type);
  std::vector<std::string> user_designate_shape_order_vec;
  (void)AttrUtils::GetListStr(op_desc, ATTR_USER_DESIGNEATE_SHAPE_ORDER, user_designate_shape_order_vec);
  for (const auto &s : user_designate_shape_order_vec) {
    user_designate_shape_order.push_back(s);
  }
  for (uint32_t i = 0U; i < batch_num; ++i) {
    std::vector<int64_t> batch_shape;
    const std::string attr_name = ATTR_NAME_PRED_VALUE + "_" + std::to_string(i);
    if (!AttrUtils::GetListInt(op_desc, attr_name, batch_shape)) {
      REPORT_INNER_ERR_MSG("E19999", "Failed to get attribute %s from op %s(%s).", attr_name.c_str(),
                           op_desc->GetName().c_str(), op_desc->GetType().c_str());
      GELOGE(FAILED, "[Get][Attr] Failed to get attribute %s from op %s(%s).", attr_name.c_str(),
             op_desc->GetName().c_str(), op_desc->GetType().c_str());
      batch_info.clear();
      return FAILED;
    }
    batch_info.push_back(batch_shape);
  }
  return SUCCESS;
}

Status CollectModelIoNodes(const ComputeGraphPtr &graph, ModelIoNodes &io_nodes) {
  uint32_t data_index = 0U;
  const std::set<std::string> kDataOpTypes{DATA, REFDATA, AIPPDATA, ANN_DATA};
  for (const auto &node : graph->GetDirectNode()) {
    const auto &op_desc = node->GetOpDesc();
    GE_ASSERT_NOTNULL(op_desc);
    if (kDataOpTypes.count(op_desc->GetType()) > 0U) {
      uint32_t tmp_index = data_index++;
      if (AttrUtils::GetInt(op_desc, ATTR_NAME_INDEX, tmp_index)) {
        GELOGD("Get new data index %u, old index is %u", tmp_index, data_index - 1U);
      }
      io_nodes.input_ops[tmp_index] = op_desc;
      GELOGD("Find input node [%s], index [%u]", node->GetNamePtr(), tmp_index);
      continue;
    }
    if (op_desc->GetType() == NETOUTPUT) {
      io_nodes.output_ops.push_back(op_desc);
      GELOGD("Find output node [%s]", node->GetNamePtr());
    }
    if (op_desc->GetType() == CASE) {
      io_nodes.case_ops.push_back(op_desc);
      GELOGD("Find case node [%s]", node->GetNamePtr());
    }
  }
  return SUCCESS;
}

Status CollectDynamicBatchInfo(const std::vector<OpDescPtr> &case_ops, ModelMetaExtraInfo &extra_info) {
  for (const auto &op_desc : case_ops) {
    GE_ASSERT_SUCCESS(GetDynamicBatchInfo(op_desc, extra_info.dynamic_batch_info, extra_info.user_designate_shape_order,
                                          extra_info.dynamic_type));
  }
  return SUCCESS;
}

Status SetOm2CompatibleOmInfoList(const GeModelPtr &ge_model) {
  std::vector<int64_t> om_info;
  om_info.push_back(static_cast<int64_t>(ge_model->GetWeightSize()));
  om_info.push_back(static_cast<int64_t>(ge_model->GetTBEKernelStore().DataSize()));
  om_info.push_back(static_cast<int64_t>(ge_model->GetCustAICPUKernelStore().DataSize()));
  const auto &task_def = ge_model->GetModelTaskDefPtr();
  om_info.push_back(task_def != nullptr ? static_cast<int64_t>(task_def->ByteSizeLong()) : 0);
  // 保持 OM om_info_list 的字段结构，便于 JSON 对齐。OM2 资源以 ZIP entry 存储，
  // 不再构造旧 SO_STORE 分区，因此 so_store_size 记为 0。
  om_info.push_back(0);
  GE_CHK_BOOL_EXEC(ge::AttrUtils::SetListInt(*(ge_model.get()), "om_info_list", om_info),
                   GELOGE(FAILED, "[OM2] SetListInt of om_info_list failed.");
                   return FAILED);
  return SUCCESS;
}

static void SetMatrixInfo(const domi::AippOpParams &aipp_params, AippConfigInfo &aipp_info) {
  if (aipp_params.matrix_r0c0_size() > 0) {
    aipp_info.matrix_r0c0 = aipp_params.matrix_r0c0(0);
  }
  if (aipp_params.matrix_r0c1_size() > 0) {
    aipp_info.matrix_r0c1 = aipp_params.matrix_r0c1(0);
  }
  if (aipp_params.matrix_r0c2_size() > 0) {
    aipp_info.matrix_r0c2 = aipp_params.matrix_r0c2(0);
  }
  if (aipp_params.matrix_r1c0_size() > 0) {
    aipp_info.matrix_r1c0 = aipp_params.matrix_r1c0(0);
  }
  if (aipp_params.matrix_r1c1_size() > 0) {
    aipp_info.matrix_r1c1 = aipp_params.matrix_r1c1(0);
  }
  if (aipp_params.matrix_r1c2_size() > 0) {
    aipp_info.matrix_r1c2 = aipp_params.matrix_r1c2(0);
  }
  if (aipp_params.matrix_r2c0_size() > 0) {
    aipp_info.matrix_r2c0 = aipp_params.matrix_r2c0(0);
  }
  if (aipp_params.matrix_r2c1_size() > 0) {
    aipp_info.matrix_r2c1 = aipp_params.matrix_r2c1(0);
  }
  if (aipp_params.matrix_r2c2_size() > 0) {
    aipp_info.matrix_r2c2 = aipp_params.matrix_r2c2(0);
  }
}

static void SetBiasInfo(const domi::AippOpParams &aipp_params, AippConfigInfo &aipp_info) {
  if (aipp_params.output_bias_0_size() > 0) {
    aipp_info.output_bias_0 = aipp_params.output_bias_0(0);
  }
  if (aipp_params.output_bias_1_size() > 0) {
    aipp_info.output_bias_1 = aipp_params.output_bias_1(0);
  }
  if (aipp_params.output_bias_2_size() > 0) {
    aipp_info.output_bias_2 = aipp_params.output_bias_2(0);
  }
  if (aipp_params.input_bias_0_size() > 0) {
    aipp_info.input_bias_0 = aipp_params.input_bias_0(0);
  }
  if (aipp_params.input_bias_1_size() > 0) {
    aipp_info.input_bias_1 = aipp_params.input_bias_1(0);
  }
  if (aipp_params.input_bias_2_size() > 0) {
    aipp_info.input_bias_2 = aipp_params.input_bias_2(0);
  }
}

static void SetChnInfo(const domi::AippOpParams &aipp_params, AippConfigInfo &aipp_info) {
  aipp_info.mean_chn_0 = aipp_params.mean_chn_0();
  aipp_info.mean_chn_1 = aipp_params.mean_chn_1();
  aipp_info.mean_chn_2 = aipp_params.mean_chn_2();
  aipp_info.mean_chn_3 = aipp_params.mean_chn_3();
  aipp_info.min_chn_0 = aipp_params.min_chn_0();
  aipp_info.min_chn_1 = aipp_params.min_chn_1();
  aipp_info.min_chn_2 = aipp_params.min_chn_2();
  aipp_info.min_chn_3 = aipp_params.min_chn_3();
  if (aipp_params.var_reci_chn_0_size() > 0) {
    aipp_info.var_reci_chn_0 = aipp_params.var_reci_chn_0(0);
  }
  if (aipp_params.var_reci_chn_1_size() > 0) {
    aipp_info.var_reci_chn_1 = aipp_params.var_reci_chn_1(0);
  }
  if (aipp_params.var_reci_chn_2_size() > 0) {
    aipp_info.var_reci_chn_2 = aipp_params.var_reci_chn_2(0);
  }
  if (aipp_params.var_reci_chn_3_size() > 0) {
    aipp_info.var_reci_chn_3 = aipp_params.var_reci_chn_3(0);
  }
}

static Status ConvertAippParams2AippInfo(const domi::AippOpParams &aipp_params, AippConfigInfo &aipp_info) {
  aipp_info.aipp_mode = static_cast<int8_t>(aipp_params.aipp_mode());
  aipp_info.input_format = static_cast<int8_t>(aipp_params.input_format());
  aipp_info.related_input_rank = aipp_params.related_input_rank();
  aipp_info.src_image_size_w = aipp_params.src_image_size_w();
  aipp_info.src_image_size_h = aipp_params.src_image_size_h();
  aipp_info.crop = static_cast<int8_t>(aipp_params.crop());
  aipp_info.load_start_pos_w = aipp_params.load_start_pos_w();
  aipp_info.load_start_pos_h = aipp_params.load_start_pos_h();
  aipp_info.crop_size_w = aipp_params.crop_size_w();
  aipp_info.crop_size_h = aipp_params.crop_size_h();
  aipp_info.resize = static_cast<int8_t>(aipp_params.resize());
  aipp_info.resize_output_w = aipp_params.resize_output_w();
  aipp_info.resize_output_h = aipp_params.resize_output_h();
  aipp_info.padding = static_cast<int8_t>(aipp_params.padding());
  aipp_info.left_padding_size = aipp_params.left_padding_size();
  aipp_info.right_padding_size = aipp_params.right_padding_size();
  aipp_info.top_padding_size = aipp_params.top_padding_size();
  aipp_info.bottom_padding_size = aipp_params.bottom_padding_size();
  aipp_info.csc_switch = static_cast<int8_t>(aipp_params.csc_switch());
  aipp_info.rbuv_swap_switch = static_cast<int8_t>(aipp_params.rbuv_swap_switch());
  aipp_info.ax_swap_switch = static_cast<int8_t>(aipp_params.ax_swap_switch());
  aipp_info.single_line_mode = static_cast<int8_t>(aipp_params.single_line_mode());
  aipp_info.support_rotation = static_cast<int8_t>(aipp_params.support_rotation());
  aipp_info.max_src_image_size = aipp_params.max_src_image_size();

  SetMatrixInfo(aipp_params, aipp_info);
  SetBiasInfo(aipp_params, aipp_info);
  SetChnInfo(aipp_params, aipp_info);

  return SUCCESS;
}

static Status ParseAippModeStr(const std::string &mode, ge::InputAippType &aipp_type) {
  if (mode == "static_aipp") {
    aipp_type = ge::DATA_WITH_STATIC_AIPP;
  } else if (mode == "dynamic_aipp") {
    aipp_type = ge::DATA_WITH_DYNAMIC_AIPP;
  } else if (mode == "dynamic_aipp_conf") {
    aipp_type = ge::DYNAMIC_AIPP_NODE;
  } else {
    GELOGE(PARAM_INVALID, "[OM2] Unknown AIPP mode: %s", mode.c_str());
    return PARAM_INVALID;
  }
  return SUCCESS;
}

static size_t ResolveAippDataIndex(const std::map<std::string, uint32_t> &data_index_map,
                                   const std::string &target_name) {
  const auto iter = data_index_map.find(target_name);
  return (iter != data_index_map.end()) ? static_cast<size_t>(iter->second) : 0U;
}

static void ParseOrigInputInfoFromStr(const std::string &input_str, ge::OriginInputInfo &orig_info) {
  const auto parts = StringUtils::Split(input_str, ':');
  if (parts.size() >= 5U) {
    orig_info.format = static_cast<ge::Format>(ge::TypeUtils::SerialStringToFormat(parts[0]));
    orig_info.data_type = static_cast<ge::DataType>(ge::TypeUtils::SerialStringToDataType(parts[1]));
    orig_info.dim_num =
        static_cast<uint32_t>(std::strtol(parts[kAippDimDimNumIdx].c_str(), nullptr, kAippDecimalRadix));
  }
}

// 将 "NCHW:DT_FLOAT:data:0:4:1,3,224,224" 格式的字符串解析为 InputOutputDims
static Status ParseAippDimInfo(const std::string &info_str, ge::InputOutputDims &dims_info) {
  const auto parts = StringUtils::Split(info_str, ':');
  if (parts.size() != kAippDimPartsNum) {
    GELOGW("[OM2][AIPP] Invalid aipp dim info: %s, parts=%zu", info_str.c_str(), parts.size());
    return FAILED;
  }
  dims_info.name = parts[kAippDimNameIdx];
  errno = 0;
  dims_info.size = static_cast<uint32_t>(std::strtol(parts[kAippDimSizeIdx].c_str(), nullptr, kAippDecimalRadix));
  if (errno != 0) {
    GELOGW("[OM2][AIPP] Failed to parse dim size from: %s, errno=%d", parts[kAippDimSizeIdx].c_str(), errno);
    return FAILED;
  }
  errno = 0;
  dims_info.dim_num = static_cast<size_t>(std::strtol(parts[kAippDimDimNumIdx].c_str(), nullptr, kAippDecimalRadix));
  if (errno != 0) {
    GELOGW("[OM2][AIPP] Failed to parse dim num from: %s, errno=%d", parts[kAippDimDimNumIdx].c_str(), errno);
    return FAILED;
  }

  const auto dim_strs = StringUtils::Split(parts[kAippDimShapeIdx], ',');
  for (const auto &dim_str : dim_strs) {
    if (dim_str.empty()) {
      continue;
    }
    errno = 0;
    const int64_t dim = std::strtol(dim_str.c_str(), nullptr, kAippDecimalRadix);
    if (errno != 0) {
      GELOGW("[OM2][AIPP] Failed to parse dim from: %s, errno=%d", dim_str.c_str(), errno);
      return FAILED;
    }
    (void)dims_info.dims.emplace_back(dim);
  }
  return SUCCESS;
}

static Status ParseAippDims(const std::vector<std::string> &dim_strs,
                            std::vector<std::unique_ptr<ge::InputOutputDims>> &dims) {
  for (const auto &s : dim_strs) {
    auto dim_info = std::make_unique<ge::InputOutputDims>();
    GE_CHK_STATUS_RET(ParseAippDimInfo(s, *dim_info), "[Parse][AippDimInfo] failed for: %s", s.c_str());
    dims.push_back(std::move(dim_info));
  }
  return SUCCESS;
}

static Status ExtractAippMetaFromOpDesc(const OpDescPtr &op_desc, const std::map<std::string, uint32_t> &data_index_map,
                                        gert::GertModelDataAippMeta &meta) {
  GELOGD("[OM2] Extract AIPP meta from node: %s", op_desc->GetName().c_str());
  GeAttrValue::NamedAttrs aipp_attr;
  if (ge::AttrUtils::GetNamedAttrs(op_desc, ATTR_NAME_AIPP, aipp_attr)) {
    domi::AippOpParams aipp_params;
    GE_CHK_STATUS_RET(OpUtils::ConvertAippParams(aipp_attr, aipp_params), "[Convert][AippParams] failed, op: %s",
                      op_desc->GetName().c_str());
    meta.aipp_config_info = std::make_unique<ge::AippConfigInfo>();
    GE_CHK_STATUS_RET(ConvertAippParams2AippInfo(aipp_params, *meta.aipp_config_info),
                      "[Convert][AippInfo] failed, op: %s", op_desc->GetName().c_str());
  }
  if (meta.aipp_type == ge::DATA_WITH_DYNAMIC_AIPP) {
    const std::string *related_name = ge::AttrUtils::GetStr(op_desc, ATTR_DATA_AIPP_DATA_NAME_MAP);
    if (related_name != nullptr) {
      meta.aipp_data_index = ResolveAippDataIndex(data_index_map, *related_name);
    }
  } else {
    meta.aipp_data_index = gert::kOm2InvalidAippDataIndex;
  }
  std::vector<std::string> aipp_inputs;
  std::vector<std::string> aipp_outputs;
  (void)ge::AttrUtils::GetListStr(op_desc, ATTR_NAME_AIPP_INPUTS, aipp_inputs);
  (void)ge::AttrUtils::GetListStr(op_desc, ATTR_NAME_AIPP_OUTPUTS, aipp_outputs);
  GE_CHK_STATUS_RET(ParseAippDims(aipp_inputs, meta.aipp_input_dims));
  GE_CHK_STATUS_RET(ParseAippDims(aipp_outputs, meta.aipp_output_dims));
  if (!aipp_inputs.empty()) {
    meta.orig_input_info = std::make_unique<ge::OriginInputInfo>();
    ParseOrigInputInfoFromStr(aipp_inputs[0], *meta.orig_input_info);
  }
  return SUCCESS;
}

static Status CollectAippMetas(const ComputeGraphPtr &graph, gert::GertModelDataModelMeta &model_meta) {
  std::map<std::string, uint32_t> data_index_map;
  for (const auto &node : graph->GetDirectNode()) {
    const auto op_desc = node->GetOpDesc();
    if (op_desc != nullptr) {
      uint32_t index = 0U;
      if (ge::AttrUtils::GetInt(op_desc, ATTR_NAME_INDEX, index)) {
        data_index_map[op_desc->GetName()] = index;
      }
    }
  }

  for (const auto &node : graph->GetDirectNode()) {
    const auto op_desc = node->GetOpDesc();
    if (op_desc == nullptr) {
      continue;
    }
    const std::string *mode = ge::AttrUtils::GetStr(op_desc, ATTR_DATA_RELATED_AIPP_MODE);
    if (mode == nullptr) {
      continue;
    }
    GELOGI("[OM2] Found AIPP node: %s, mode=%s", op_desc->GetName().c_str(), mode->c_str());
    ge::InputAippType aipp_type;
    GE_CHK_STATUS_RET(ParseAippModeStr(*mode, aipp_type), "[Parse][AippMode] Unknown AIPP mode for node: %s",
                      op_desc->GetName().c_str());
    uint32_t input_index = 0U;
    (void)ge::AttrUtils::GetInt(op_desc, ATTR_NAME_INDEX, input_index);
    if (input_index >= model_meta.aipp_infos.size()) {
      model_meta.aipp_infos.resize(input_index + 1U);
    }
    if (!model_meta.aipp_infos[input_index]) {
      model_meta.aipp_infos[input_index] = std::make_unique<gert::GertModelDataAippMeta>();
    }
    gert::GertModelDataAippMeta &meta = *model_meta.aipp_infos[input_index];
    meta.aipp_type = aipp_type;
    const Status ret = ExtractAippMetaFromOpDesc(op_desc, data_index_map, meta);
    if (ret != SUCCESS) {
      GELOGE(ret, "[OM2] ExtractAippMetaFromOpDesc failed for node: %s", op_desc->GetName().c_str());
      return ret;
    }
  }
  GELOGI("[OM2] Collected %zu AIPP metas", model_meta.aipp_infos.size());
  return SUCCESS;
}

Status CollectSerializableCustomOps(const std::set<std::string> &used_custom_op_types,
                                    std::vector<std::pair<std::string, PortableOp *>> &serializable_ops) {
  // OM2 离线打包要求全部 custom store 自定义算子实现 PortableOp（非 Portable 形态已由
  // CheckCustomNodeCapabilities 在构建期拦截）；此处判空保留为防御，仅 PortableOp 携带序列化数据。
  serializable_ops.reserve(used_custom_op_types.size());
  for (const auto &op_type_str : used_custom_op_types) {
    auto serializable_op = CustomOpFactory::GetCustomOpCommonCapability<PortableOp>(AscendString(op_type_str.c_str()));
    if (serializable_op != nullptr) {
      (void)serializable_ops.emplace_back(op_type_str, serializable_op);
    }
  }
  return SUCCESS;
}

Status SerializeCustomOpToBinary(const std::string &op_type, PortableOp *serializable_op,
                                 std::vector<std::unique_ptr<gert::GertModelDataFile>> &kernel_binaries) {
  if (serializable_op == nullptr) {
    GELOGE(FAILED, "[OM2] serializable custom op is null, op_type:%s", op_type.c_str());
    return FAILED;
  }
  std::vector<uint8_t> buffer;
  const auto ret = serializable_op->Serialize(buffer);
  if (ret != GRAPH_SUCCESS) {
    GELOGE(ret, "[OM2] serialize failed, op_type:%s", op_type.c_str());
    return ret;
  }
  if (buffer.empty()) {
    GELOGE(FAILED, "[OM2][CUSTOM OP] serialized buffer is empty, op_type:%s", op_type.c_str());
    return FAILED;
  }
  auto bin_data = new (std::nothrow) uint8_t[buffer.size()];
  if (bin_data == nullptr) {
    GELOGE(FAILED, "[Allocate][Mem]Allocate mem failed");
    return FAILED;
  }
  auto kb = std::make_unique<gert::GertModelDataFile>();
  kb->data = ge::ReadonlyByteBuffer(bin_data, ge::ConditionalDeleter{true});
  kb->data_size = buffer.size();
  GE_ASSERT_EOK(memcpy_s(bin_data, buffer.size(), buffer.data(), buffer.size()));
  const size_t hash_id = std::hash<std::string>{}(std::string(kb->data.get(), kb->data.get() + kb->data_size));
  const auto entry_path = op_type + "_" + std::to_string(hash_id) + "_CustomKernel.bin";
  kb->file_name = gert::GertMakeStr(entry_path);
  kernel_binaries.push_back(std::move(kb));
  return SUCCESS;
}

void CollectTbeKernels(const GeModelPtr &ge_model,
                       std::vector<std::unique_ptr<gert::GertModelDataFile>> &kernel_binaries,
                       std::unordered_set<std::string> &added_kernel_files) {
  const auto &graph = ge_model->GetGraph();
  const auto &tbe_kernel_store = ge_model->GetTBEKernelStore();
  for (const auto &node : graph->GetNodes(graph->GetGraphUnknownFlag())) {
    std::string kernel_name;
    const auto kernel_name_ptr = AttrUtils::GetStr(node->GetOpDesc(), kAttrKernelName);
    if (kernel_name_ptr != nullptr) {
      kernel_name = *kernel_name_ptr;
    }
    auto kernel_bin = tbe_kernel_store.FindKernel(kernel_name);
    if (kernel_bin != nullptr) {
      const std::string file_name = Om2CodegenUtils::GetKernelNameWithExtension(kernel_name, kernel_bin->GetBinData(),
                                                                                kernel_bin->GetBinDataSize());
      if (added_kernel_files.count(file_name) == 0) {
        gert::GertModelDataFile kb;
        kb.file_name = gert::GertMakeStr(file_name);
        kb.data = ge::ReadonlyByteBuffer(kernel_bin->GetBinData(), ge::ConditionalDeleter{false});
        kb.data_size = kernel_bin->GetBinDataSize();
        kernel_binaries.push_back(std::make_unique<gert::GertModelDataFile>(std::move(kb)));
        (void)added_kernel_files.insert(file_name);
      }
    }

    std::string atomic_kernel_name;
    const auto atomic_kernel_name_ptr = AttrUtils::GetStr(node->GetOpDesc(), ATOMIC_ATTR_TBE_KERNEL_NAME);
    if (atomic_kernel_name_ptr != nullptr) {
      atomic_kernel_name = *atomic_kernel_name_ptr;
    }
    if (!atomic_kernel_name.empty()) {
      const auto atomic_kernel_bin = tbe_kernel_store.FindKernel(atomic_kernel_name);
      if (atomic_kernel_bin != nullptr) {
        const std::string file_name = Om2CodegenUtils::GetKernelNameWithExtension(
            atomic_kernel_name, atomic_kernel_bin->GetBinData(), atomic_kernel_bin->GetBinDataSize());
        if (added_kernel_files.count(file_name) == 0) {
          gert::GertModelDataFile kb;
          kb.file_name = gert::GertMakeStr(file_name);
          kb.data = ge::ReadonlyByteBuffer(atomic_kernel_bin->GetBinData(), ge::ConditionalDeleter{false});
          kb.data_size = atomic_kernel_bin->GetBinDataSize();
          kernel_binaries.push_back(std::make_unique<gert::GertModelDataFile>(std::move(kb)));
          (void)added_kernel_files.insert(file_name);
        }
      }
    }

    // 声明式（Annotated）自定义算子 multi-launch
    // 前端 EmitAnnotatedArgsLaunchTasks 按ATTR_NAME_CUSTOM_LAUNCH_PREFIX + "<i>_" 前缀写节点属性
    // 文件命名与 BuildKernelRegistryForAnnotatedCustom/BuildKernelRegistryForAicore 注册记录的 file_name 同源
    // （含 `__kernel` 的普通/atomic/Annotated kernel 均使用带内容 hash 的 GetKernelNameWithExtension）；
    // kernel 同名不同内容在 ModelBuilder::AddTBEKernelToStore 中按 last-writer-wins 覆盖 store
    // 此场景下会在 launch_idx 中多次循环，但 FindKernel 的结果都是最后一次覆盖写后的 kernel_bin，
    // 且按最终归档文件名去重，不会重复收集。
    for (size_t launch_idx = 0U;; ++launch_idx) {
      const std::string prefix = ATTR_NAME_CUSTOM_LAUNCH_PREFIX + std::to_string(launch_idx) + "_";
      std::string launch_kernel_name;
      if (!AttrUtils::GetStr(node->GetOpDesc(), prefix + ATTR_NAME_TBE_KERNEL_NAME, launch_kernel_name) ||
          launch_kernel_name.empty()) {
        break;
      }
      const auto launch_kernel_bin = tbe_kernel_store.FindKernel(launch_kernel_name);
      if (launch_kernel_bin != nullptr) {
        const std::string file_name = Om2CodegenUtils::GetKernelNameWithExtension(
            launch_kernel_name, launch_kernel_bin->GetBinData(), launch_kernel_bin->GetBinDataSize());
        if (added_kernel_files.count(file_name) == 0) {
          gert::GertModelDataFile kb;
          kb.file_name = gert::GertMakeStr(file_name);
          kb.data = ge::ReadonlyByteBuffer(launch_kernel_bin->GetBinData(), ge::ConditionalDeleter{false});
          kb.data_size = launch_kernel_bin->GetBinDataSize();
          kernel_binaries.push_back(std::make_unique<gert::GertModelDataFile>(std::move(kb)));
          (void)added_kernel_files.insert(file_name);
        }
      }
    }
  }
}

void CollectCustAicpuKernels(const GeModelPtr &ge_model,
                             std::vector<std::unique_ptr<gert::GertModelDataFile>> &kernel_binaries,
                             std::unordered_set<std::string> &added_kernel_files) {
  const auto &graph = ge_model->GetGraph();
  const auto &cust_aicpu_kernel_store = ge_model->GetCustAICPUKernelStore();
  if (cust_aicpu_kernel_store.DataSize() > 0U) {
    for (const auto &node : graph->GetNodes(graph->GetGraphUnknownFlag())) {
      const auto op_desc = node->GetOpDesc();
      GE_IF_BOOL_EXEC(op_desc == nullptr, continue);
      const auto cust_aicpu_kernel = op_desc->TryGetExtAttr(OP_EXTATTR_CUSTAICPU_KERNEL, CustAICPUKernelPtr());
      GE_IF_BOOL_EXEC(cust_aicpu_kernel == nullptr, continue);
      std::string kernel_name = cust_aicpu_kernel->GetName();
      auto kernel_bin = cust_aicpu_kernel_store.FindKernel(kernel_name);
      if (kernel_bin != nullptr) {
        const size_t hash_id = std::hash<std::string>{}(
            std::string(reinterpret_cast<const char *>(kernel_bin->GetBinData()), kernel_bin->GetBinDataSize()));
        const std::string file_name = std::to_string(hash_id) + "_CustAicpuKernel.o";
        if (added_kernel_files.count(file_name) == 0) {
          gert::GertModelDataFile kb;
          kb.file_name = gert::GertMakeStr(file_name);
          kb.data = ge::ReadonlyByteBuffer(kernel_bin->GetBinData(), ge::ConditionalDeleter{false});
          kb.data_size = kernel_bin->GetBinDataSize();
          kernel_binaries.push_back(std::make_unique<gert::GertModelDataFile>(std::move(kb)));
          (void)added_kernel_files.insert(file_name);
        }
      }
    }
  }
}

Status BuildModelInputDescs(const ModelIoNodes &io_nodes, gert::GertModelDataModelMeta &model_meta) {
  for (const auto &[index, op_desc] : io_nodes.input_ops) {
    (void)index;
    const auto &tensor_desc = op_desc->GetInputDescPtr(0);
    GE_ASSERT_NOTNULL(tensor_desc);

    gert::GertTensorDesc desc = gert::MakeGertTensorDesc(op_desc->GetName(), tensor_desc->GetDataType(),
                                                         tensor_desc->GetFormat(), tensor_desc->GetShape().GetDims());

    int64_t input_size = 0;
    const auto output_desc = op_desc->GetOutputDescPtr(0U);
    if ((output_desc != nullptr) && AttrUtils::GetInt(*output_desc, ATTR_NAME_SPECIAL_INPUT_SIZE, input_size) &&
        (input_size > 0)) {
      desc.size = static_cast<size_t>(input_size);
    } else {
      GE_CHK_STATUS_RET(TensorUtils::GetSize(*tensor_desc, input_size), "[Get][InputSize] failed for op: %s.",
                        op_desc->GetName().c_str());
      desc.size = static_cast<size_t>(input_size);
    }

    std::vector<std::pair<int64_t, int64_t>> range;
    if (tensor_desc->GetShapeRange(range) == SUCCESS) {
      desc.shape_range = range;
    }

    gert::GertTensorDesc desc_v2 = gert::MakeGertTensorDesc(desc);
    std::vector<int64_t> model_input_dims;
    if (op_desc->HasAttr(ATTR_NAME_INPUT_DIMS)) {
      (void)AttrUtils::GetListInt(op_desc, ATTR_NAME_INPUT_DIMS, model_input_dims);
    } else {
      model_input_dims = tensor_desc->GetShape().GetDims();
    }
    desc_v2.shape = model_input_dims;

    std::vector<int64_t> origin_input_dims;
    if (op_desc->HasAttr(ATTR_MBATCH_ORIGIN_INPUT_DIMS) &&
        AttrUtils::GetListInt(op_desc, ATTR_MBATCH_ORIGIN_INPUT_DIMS, origin_input_dims)) {
      model_meta.origin_input_dims.push_back(origin_input_dims);
    } else {
      model_meta.origin_input_dims.push_back(tensor_desc->GetShape().GetDims());
    }

    model_meta.input_desc.push_back(std::move(desc));
    model_meta.input_desc_v2.push_back(std::move(desc_v2));
  }
  return SUCCESS;
}

Status BuildSingleOutputDesc(const OpDescPtr &op_desc, const std::vector<std::string> &out_node_name, const size_t i,
                             gert::GertModelDataModelMeta &model_meta) {
  const auto out_size = op_desc->GetInputsSize();
  const auto src_name = op_desc->GetSrcName();
  const auto src_index = op_desc->GetSrcIndex();
  std::string output_name;
  if (out_size == out_node_name.size()) {
    const bool contains_colon = out_node_name[i].find(':') != std::string::npos;
    output_name = contains_colon ? out_node_name[i] : (out_node_name[i] + ":" + std::to_string(src_index[i]));
  } else {
    output_name = std::string("output_") + std::to_string(i) + "_" + src_name[i] + "_" + std::to_string(src_index[i]);
  }

  const auto &tensor_desc = op_desc->GetInputDescPtr(static_cast<uint32_t>(i));
  GE_ASSERT_NOTNULL(tensor_desc);

  gert::GertTensorDesc desc = gert::MakeGertTensorDesc(output_name, tensor_desc->GetDataType(),
                                                       tensor_desc->GetFormat(), tensor_desc->GetShape().GetDims());

  int64_t tensor_size = 0;
  if (AttrUtils::GetInt(tensor_desc, ATTR_NAME_SPECIAL_OUTPUT_SIZE, tensor_size) && (tensor_size > 0)) {
    desc.size = static_cast<size_t>(tensor_size);
  } else {
    (void)TensorUtils::GetTensorSizeInBytes(*tensor_desc, tensor_size);
    desc.size = static_cast<size_t>(tensor_size);
  }

  std::vector<std::pair<int64_t, int64_t>> range;
  if (tensor_desc->GetShapeRange(range) == SUCCESS) {
    desc.shape_range = range;
  }

  gert::GertTensorDesc desc_v2 = gert::MakeGertTensorDesc(desc);
  model_meta.output_desc.push_back(std::move(desc));
  model_meta.output_desc_v2.push_back(std::move(desc_v2));
  return SUCCESS;
}

Status BuildModelOutputDescs(const GeModelPtr &ge_model, const ModelIoNodes &io_nodes, ModelMetaExtraInfo &extra_info,
                             gert::GertModelDataModelMeta &model_meta) {
  std::vector<std::string> out_node_name;
  (void)AttrUtils::GetListStr(ge_model, ATTR_MODEL_OUT_NODES_NAME, out_node_name);

  for (const auto &op_desc : io_nodes.output_ops) {
    const auto out_size = op_desc->GetInputsSize();
    const auto src_name = op_desc->GetSrcName();
    const auto src_index = op_desc->GetSrcIndex();
    GE_ASSERT_TRUE(src_name.size() >= out_size && src_index.size() >= out_size);

    for (size_t i = 0UL; i < out_size; ++i) {
      GE_CHK_STATUS_RET_NOLOG(BuildSingleOutputDesc(op_desc, out_node_name, i, model_meta));
    }

    std::vector<std::string> shape_info;
    if (AttrUtils::GetListStr(op_desc, ATTR_NAME_DYNAMIC_OUTPUT_DIMS, shape_info)) {
      for (const auto &s : shape_info) {
        extra_info.dynamic_output_shape.push_back(s);
      }
    }
  }
  return SUCCESS;
}

Status FillModelMetaScalars(const GeModelPtr &ge_model, const ModelIoNodes &io_nodes, ModelMetaExtraInfo &extra_info,
                            gert::GertModelDataModelMeta &model_meta) {
  GE_ASSERT_SUCCESS(CollectDynamicBatchInfo(io_nodes.case_ops, extra_info));

  model_meta.model_name = gert::GertMakeStr(ge_model->GetName());
  int64_t work_size = 0;
  (void)AttrUtils::GetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, work_size);
  model_meta.work_size = static_cast<uint64_t>(work_size);
  int64_t zero_copy_size = 0;
  (void)AttrUtils::GetInt(ge_model, ATTR_MODEL_ZERO_COPY_MEMORY_SIZE, zero_copy_size);
  model_meta.zero_copy_size = zero_copy_size;
  model_meta.dynamic_batch_info = extra_info.dynamic_batch_info;
  model_meta.dynamic_type = extra_info.dynamic_type;
  const std::vector<std::string> dynamic_output_shape = extra_info.dynamic_output_shape;
  for (const auto &s : dynamic_output_shape) {
    (void)model_meta.dynamic_output_shape.emplace_back(gert::GertMakeStr(s));
  }
  const std::vector<std::string> user_designate_shape_order = extra_info.user_designate_shape_order;
  for (const auto &s : user_designate_shape_order) {
    (void)model_meta.user_designate_shape_order.emplace_back(gert::GertMakeStr(s));
  }
  return SUCCESS;
}

}  // namespace

Status Om2PackageHelper::SaveToOmRootModel(const GeRootModelPtr &ge_root_model, const std::string &output_file,
                                           ModelBufferData &model, const bool is_unknown_shape) {
  GE_ASSERT_NOTNULL(ge_root_model, "[OM2] ge_root_model is nullptr");
  GE_ASSERT_TRUE(!output_file.empty(), "[OM2] Empty path of output file is invalid");
  const auto &name_to_ge_model = ge_root_model->GetSubgraphInstanceNameToModel();
  GE_ASSERT_TRUE(!name_to_ge_model.empty(), "[OM2] No subgraphs found in ge_root_model");

  if (!is_unknown_shape) {
    auto &model_root = name_to_ge_model.begin()->second;
    return SaveToOmModel(model_root, output_file, model, ge_root_model);
  }

  // Both ATC file export and aclgrphBuildModel buffer export use this entry.
  // Online dynamic models are built separately through EnsureGertModelData.
  GELOGE(FAILED, "[OM2] Unknown shape models are not supported for offline .om2 format conversion");
  (void)REPORT_PREDEFINED_ERR_MSG(
      "E10055", std::vector<const char *>({"reason"}),
      std::vector<const char *>({"Unknown shape models are not supported for offline .om2 format conversion"}));
  return FAILED;
}

Status Om2PackageHelper::SaveToOmModel(const GeModelPtr &ge_model, const std::string &output_file,
                                       ModelBufferData &model, const GeRootModelPtr &ge_root_model) {
  GE_ASSERT_NOTNULL(ge_model, "ge_model is nullptr");
  GE_ASSERT_TRUE(!output_file.empty(), "[OM2] Empty path of the output file is invalid");

  gert::GertModelData model_data;
  GE_ASSERT_SUCCESS(BuildOm2ModelData(ge_model, model_data, ge_root_model, true));

  const std::string writer_path = (!is_offline_ && !ge_model->GetName().empty()) ? ge_model->GetName() : output_file;
  GE_ASSERT_SUCCESS(gert::SerializeGertModelData(model_data, model, is_offline_, writer_path));

  GELOGI("[OM2] Successfully created OM2 model");
  return SUCCESS;
}

void Om2PackageHelper::SetSaveMode(const bool val) {
  is_offline_ = val;
}

Status Om2PackageHelper::RelocateExternalWeights(const std::string &output_file_name, const ModelBufferData &model,
                                                 ModelBufferData &relocated_model, bool &relocated) {
  relocated = false;
  std::map<std::string, std::string> old_file_to_new_file;
  gert::GertBuffer relocated_buffer;
  GE_ASSERT_SUCCESS(gert::RepackOm2ModelData(output_file_name, model.data.get(), model.length, relocated_buffer,
                                             old_file_to_new_file));
  if (old_file_to_new_file.empty()) {
    return SUCCESS;
  }
  relocated_model.data = relocated_buffer.data;
  relocated_model.length = relocated_buffer.length;
  GE_ASSERT_SUCCESS(FileConstantUtils::MoveExternalWeightFiles(old_file_to_new_file));
  relocated = true;
  return SUCCESS;
}

Status Om2PackageHelper::ExtractVisualJson(const void *model_data, size_t model_len, std::string &json_out) {
  GE_ASSERT_NOTNULL(model_data, "[OM2] model_data is nullptr");
  GE_ASSERT_TRUE(model_len > 0U, "[OM2] model_len is 0");

  gert::GertModelData om2_data;
  const uint32_t deserialize_ret =
      gert::DeserializeGertVisualJson(static_cast<const uint8_t *>(model_data), model_len, &om2_data);
  const bool visual_json_valid = (!om2_data.models.empty() && (om2_data.models[0]->debug != nullptr) &&
                                  (om2_data.models[0]->debug->visual_json != nullptr));
  if ((deserialize_ret != 0U) || !visual_json_valid) {
    const auto report_extract_failed = [](const char *reason) {
      (void)REPORT_PREDEFINED_ERR_MSG(
          "E10059", std::vector<const char *>({"stage", "reason"}),
          std::vector<const char *>({"Extracting the visual JSON from the OM2 model", reason}));
      GELOGE(FAILED, "[OM2] Extracting the visual JSON from the OM2 model failed. Reason: %s", reason);
    };
    report_extract_failed((deserialize_ret != 0U)
                              ? "Failed to deserialize the OM2 model data, the model data may be damaged or is not a "
                                "valid OM2 model"
                              : "The visual JSON is missing in the OM2 model, regenerate the OM2 model with the "
                                "matching ATC and retry");
    return FAILED;
  }

  json_out = gert::GertGetStr(om2_data.models[0]->debug->visual_json);
  GELOGI("[OM2] Extracted visual JSON, size:%zu bytes", json_out.size());
  return SUCCESS;
}

Status Om2PackageHelper::BuildProgramBody(const GeModelPtr &ge_model, gert::GertModelData &model_data,
                                          gert::GertModelDataModel &unit,
                                          std::unique_ptr<gert::GertModelDataFile> &var_weight_slot,
                                          const size_t model_index, const bool is_offline) {
  GELOGI("[OM2] Begin to build program body");
  auto &body = *unit.runtime;
  Om2Codegen codegen;
  GE_ASSERT_SUCCESS(codegen.Om2CodegenAndCompile(ge_model, model_data, unit, var_weight_slot, model_index, is_offline));
  GE_ASSERT_TRUE(!body.source_artifacts.empty());

  for (const auto &artifact : body.source_artifacts) {
    if (std::string(gert::GertGetStr(artifact.file_name)).find(".so") != std::string::npos) {
      body.so_artifact.file_name = gert::GertMakeStr(artifact.file_name);
      body.so_artifact.data = gert::GertMakeFileData(artifact.data.get(), artifact.data_size);
      body.so_artifact.data_size = artifact.data_size;
      break;
    }
  }

  auto &const_metas = unit.constants_config->consts;
  const auto var_weight_size = (var_weight_slot != nullptr) ? var_weight_slot->data_size : 0UL;
  GELOGI("[OM2] Successfully built program body, artifacts count=%zu, const_metas count=%zu, var_weight_size=%" PRIu64,
         body.source_artifacts.size(), const_metas.size(), var_weight_size);
  return SUCCESS;
}

Status Om2PackageHelper::BuildCustomSharedLibs(const GeRootModelPtr &ge_root_model, gert::GertModelData &model_data) {
  GELOGI("[OM2] Begin to build custom kernel shared libraries");
  GE_ASSERT_NOTNULL(ge_root_model);
  if (!OpSoStoreUtils::IsSoBinType(ge_root_model->GetSoInOmFlag(), SoBinType::kCustomOp)) {
    return SUCCESS;
  }
  GE_ASSERT_SUCCESS(ReadCustomOpSoToBuffer(ge_root_model->GetCustomOpSoSet(), model_data.custom_ops->libraries));
  GELOGI("[OM2] Save %zu custom op so to OpSoStore success.", ge_root_model->GetCustomOpSoSet().size());
  return SUCCESS;
}

Status Om2PackageHelper::ReadCustomOpSoToBuffer(
    const std::unordered_set<std::string> &ops_so_set,
    std::vector<std::unique_ptr<gert::GertModelDataFile>> &shared_lib_binaries) {
  for (const auto &op_so : ops_so_set) {
    uint32_t bin_len = 0U;
    auto op_so_bin = GetBinDataFromFile(op_so, bin_len);
    GE_ASSERT_NOTNULL(op_so_bin, "open so fail, path=%s", op_so.c_str());
    const auto &pos = op_so.find_last_of("/");
    GE_ASSERT_TRUE(pos != std::string::npos);
    const auto &so_name = op_so.substr(pos + 1UL);
    const size_t hash_id = std::hash<std::string>{}(std::string(op_so_bin.get(), op_so_bin.get() + bin_len));
    auto kb = std::make_unique<gert::GertModelDataFile>();
    kb->file_name = gert::GertMakeStr(std::to_string(bin_len) + "_" + std::to_string(hash_id) + "_" + so_name);
    kb->data = ge::ReadonlyByteBuffer(reinterpret_cast<uint8_t *>(op_so_bin.release()), ge::ConditionalDeleter{true});
    kb->data_size = bin_len;
    (void)shared_lib_binaries.emplace_back(std::move(kb));

    GELOGD("[OM2] Serialized custom op so '%s', bin size:%zu bytes", so_name.c_str(), bin_len);
  }
  return SUCCESS;
}

Status Om2PackageHelper::CollectUsedCustomOpTypes(const GeRootModelPtr &ge_root_model,
                                                  std::set<std::string> &used_custom_op_types) {
  // 注：收集按承载口径（含 kBottom + kHccl），而 OM2 加载期稳定部分代码当前仍按单参
  // CreateOrGetCustomOp（kTop + kCustom）解析，暂不识别 kBottom + kHccl 注册项。
  // 该组合（kBottom + kHccl 且实现 PortableOp）的 OM2 加载适配由后续独立需求承担。
  if (ge_root_model->GetRootGraph() != nullptr) {
    const auto &root_graph = ge_root_model->GetRootGraph();
    const auto custom_op_registry = CustomOpFactory::GetGlobalRegistryPtr();
    for (const auto &node : root_graph->GetAllNodes()) {
      const std::string op_type = node->GetType();
      const AscendString ascend_op_type(op_type.c_str());
      if ((custom_op_registry != nullptr) && custom_op_registry->IsCustomOpToBeCollected(ascend_op_type)) {
        (void)used_custom_op_types.insert(op_type);
      }
    }
  }

  // subgraph_instance_name_to_model_ 中的 GeModel 可能持有独立的 ComputeGraph 对象，
  // 这些子图未必通过 AddSubgraph 挂入 root_graph 的子图树，因此无法被上方 GetAllNodes() 遍历到。
  // 典型场景：编译分区后各分区独立持有自己的 ComputeGraph，或反序列化时每个 GeModel 单独还原图对象。
  // 此处需额外遍历，以确保这类游离子图中的自定义算子也被收集到。
  const auto &subgraph_map = ge_root_model->GetSubgraphInstanceNameToModel();
  for (const auto &subgraph_pair : subgraph_map) {
    const auto &ge_model = subgraph_pair.second;
    if (ge_model == nullptr || ge_model->GetGraph() == nullptr) {
      continue;
    }
    const auto &graph = ge_model->GetGraph();
    const auto custom_op_registry = CustomOpFactory::GetGlobalRegistryPtr();
    if (graph == ge_root_model->GetRootGraph()) {
      continue;
    }
    for (const auto &node : graph->GetAllNodes()) {
      const std::string op_type = node->GetType();
      const AscendString ascend_op_type(op_type.c_str());
      if ((custom_op_registry != nullptr) && custom_op_registry->IsCustomOpToBeCollected(ascend_op_type)) {
        (void)used_custom_op_types.insert(op_type);
      }
    }
  }
  return SUCCESS;
}

Status Om2PackageHelper::BuildCustomKernelBinaries(const GeRootModelPtr &ge_root_model,
                                                   gert::GertModelData &model_data) {
  GELOGI("[OM2] Begin to build custom kernel binaries");
  auto &kernel_binaries = model_data.custom_ops->binaries;

  std::set<std::string> used_custom_op_types;
  GE_ASSERT_SUCCESS(CollectUsedCustomOpTypes(ge_root_model, used_custom_op_types));
  if (used_custom_op_types.empty()) {
    GELOGI("[OM2] No custom ops used in graph, skip building custom kernels.");
    return SUCCESS;
  }

  std::vector<std::pair<std::string, PortableOp *>> serializable_ops;
  GE_CHK_STATUS_RET_NOLOG(CollectSerializableCustomOps(used_custom_op_types, serializable_ops));
  for (const auto &[op_type, serializable_op] : serializable_ops) {
    GE_CHK_STATUS_RET_NOLOG(SerializeCustomOpToBinary(op_type, serializable_op, kernel_binaries));
  }
  GELOGI("[OM2] Successfully built custom kernel binaries, count=%zu", kernel_binaries.size());
  return SUCCESS;
}

Status Om2PackageHelper::BuildKernelBinaries(const GeModelPtr &ge_model, gert::GertModelData &model_data) {
  GELOGI("[OM2] Begin to build kernel binaries");
  GE_ASSERT_NOTNULL(ge_model);
  const auto &graph = ge_model->GetGraph();
  GE_ASSERT_NOTNULL(graph);
  auto &kernel_binaries = model_data.kernels->binaries;
  std::unordered_set<std::string> added_kernel_files;

  CollectTbeKernels(ge_model, kernel_binaries, added_kernel_files);
  CollectCustAicpuKernels(ge_model, kernel_binaries, added_kernel_files);
  GELOGI("[OM2] Successfully built kernel binaries, count=%zu", kernel_binaries.size());
  return SUCCESS;
}

Status Om2PackageHelper::BuildModelMeta(const GeModelPtr &ge_model, gert::GertModelDataModel &unit) {
  GELOGI("[OM2] Begin to build model meta");
  const auto &graph = ge_model->GetGraph();
  GE_ASSERT_NOTNULL(graph);
  gert::GertModelDataModelMeta &model_meta = *unit.model_meta;

  ModelIoNodes io_nodes;
  GE_ASSERT_SUCCESS(CollectModelIoNodes(graph, io_nodes));
  ModelMetaExtraInfo extra_info;

  GE_CHK_STATUS_RET_NOLOG(BuildModelInputDescs(io_nodes, model_meta));
  if (unit.execution_type == gert::GertModelExecutionType::kDynamic) {
    GE_CHK_STATUS_RET_NOLOG(BuildDynamicOutputDescs(ge_model, io_nodes.output_ops, model_meta));
  } else {
    GE_CHK_STATUS_RET_NOLOG(BuildModelOutputDescs(ge_model, io_nodes, extra_info, model_meta));
  }
  GE_CHK_STATUS_RET_NOLOG(FillModelMetaScalars(ge_model, io_nodes, extra_info, model_meta));
  GE_CHK_STATUS_RET(CollectAippMetas(graph, model_meta));

  GELOGI("[OM2] Successfully built model meta");
  return SUCCESS;
}

Status Om2PackageHelper::BuildConstantsData(const GeModelPtr &ge_model, gert::GertModelDataModel &unit,
                                            std::unique_ptr<gert::GertModelDataFile> &weight_slot,
                                            const size_t model_index) {
  GELOGI("[OM2] Begin to build constants data");
  gert::GertModelDataConstantsConfig &config = *unit.constants_config;
  auto &const_metas = config.consts;

  bool has_internal_const = false;
  for (const auto &const_meta : const_metas) {
    if (std::string(gert::GertGetStr(const_meta->type)) == "INTERNAL") {
      has_internal_const = true;
      break;
    }
  }

  config.internal_weight_size = has_internal_const ? ge_model->GetWeightSize() : 0U;
  if (has_internal_const) {
    const uint8_t *weight_ptr = ge_model->GetWeightData();
    GE_ASSERT_NOTNULL(weight_ptr, "[OM2] Weight data pointer is null");
    weight_slot = std::make_unique<gert::GertModelDataFile>();
    weight_slot->data_size = static_cast<uint64_t>(ge_model->GetWeightSize());
    weight_slot->file_name =
        gert::GertMakeStr(gert::FormatOm2Path("%s%zu", gert::OM2_CONSTANTS_FILE_PREFIX, model_index));
    weight_slot->data = ge::ReadonlyByteBuffer(weight_ptr, ge::ConditionalDeleter{false});
  }

  GELOGI("[OM2] Successfully built constants data, internal_weight_size=%zu bytes, consts count=%zu",
         config.internal_weight_size, config.consts.size());
  return SUCCESS;
}

Status Om2PackageHelper::BuildDebugInfo(const GeModelPtr &ge_model, gert::GertModelDataModel &unit) {
  GELOGI("[OM2] Begin to build debug info");
  const auto &graph = ge_model->GetGraph();
  GE_ASSERT_NOTNULL(graph);
  gert::GertModelDataDebug &debug_info = *unit.debug;

  auto op_attr_object = JsonFile::json::object();
  for (const auto &node : graph->GetNodes(graph->GetGraphUnknownFlag())) {
    const auto &op_desc = node->GetOpDesc();
    GE_ASSERT_NOTNULL(op_desc);
    std::vector<std::string> original_op_names;
    if (AttrUtils::GetListStr(op_desc, ATTR_NAME_DATA_DUMP_ORIGIN_OP_NAMES, original_op_names) &&
        !original_op_names.empty()) {
      auto attr_value_object = JsonFile::json::object();
      attr_value_object["type"] = "LIST_STRING";
      attr_value_object["value"] = original_op_names;

      auto op_attr_entry = JsonFile::json::object();
      op_attr_entry[ATTR_NAME_DATA_DUMP_ORIGIN_OP_NAMES] = attr_value_object;

      op_attr_object[op_desc->GetName()] = op_attr_entry;
    }
  }
  const JsonFile op_attr_json(op_attr_object);
  unit.op_attr_json = gert::GertMakeStr(op_attr_json.Dump());

  GE_ASSERT_SUCCESS(SetOm2CompatibleOmInfoList(ge_model));
  std::string visual_json;
  GE_ASSERT_SUCCESS(VisualJsonConverter::SerializeFromGeModel(ge_model, visual_json));
  debug_info.visual_json = gert::GertMakeStr(visual_json);
  GELOGI("[OM2] Successfully built debug info");
  return SUCCESS;
}

namespace {
// 特性探测函数原型
using Om2FeatureDetectFunc = bool (*)(const gert::GertModelData &, const GeModelPtr &);

// 特性探测函数驱动表
constexpr std::array<Om2FeatureDetectFunc, 0> kOm2DetectByIndex{};
static_assert(kOm2DetectByIndex.size() == static_cast<size_t>(gert::Om2FeatureIndex::kFeatureIndexMax),
              "kOm2DetectByIndex must provide a detector for every gert::Om2FeatureIndex value");
}  // namespace

Status Om2PackageHelper::BuildManifest(gert::GertModelData &model_data, const GeModelPtr &ge_model) {
  GELOGI("[OM2] Begin to build manifest");
  gert::GertModelDataManifest &manifest = *model_data.manifest;
  manifest.atc_command = gert::GertMakeStr(domi::GetContext().atc_cmdline);
  manifest.model_num = static_cast<uint64_t>(model_data.models.size());

  // 构造compatibility数据
  manifest.compatibility.compiler_version = gert::GertMakeStr(gert::GERT_EXECUTOR_VERSION);
  // Feature List：探测本包用到的必需能力，按"上线或不兼容变更时的执行器版本"登记；
  const char *max_feature_version = nullptr;
  uint32_t max_version = 0U;
  for (const auto &feature : gert::kOm2FeatureList) {
    const auto detect = kOm2DetectByIndex[static_cast<size_t>(feature.index)];
    // 部分特性和模型相关 通过模型判断是否涉及具体特性
    if ((detect == nullptr) || (!detect(model_data, ge_model))) {
      continue;
    }
    (void)manifest.compatibility.used_features.emplace(gert::GertMakeStr(feature.name),
                                                       gert::GertMakeStr(feature.version));
    // required_executor_version 取登记特性中最大的版本号，未登记任何特性时保持为空字符串
    const uint32_t feature_version = gert::ParseVersion(feature.version);
    if (feature_version > max_version) {
      max_version = feature_version;
      max_feature_version = feature.version;
    }
    GELOGI("[OM2][FeatureList] feature registered: %s=%s", feature.name, feature.version);
  }
  if (max_feature_version != nullptr) {
    manifest.compatibility.required_executor_version = gert::GertMakeStr(max_feature_version);
  }
  GELOGI("[OM2] Successfully built manifest, compiler_version:%s, used_features:%zu, required_executor_version:%s",
         gert::GertGetStr(manifest.compatibility.compiler_version), manifest.compatibility.used_features.size(),
         gert::GertGetStr(manifest.compatibility.required_executor_version));
  return SUCCESS;
}

namespace {
// OM2 构建期拦截暂不支持的 Custom Op 能力（Python 离线序列化、eager 辅流申报、HCCL Custom 路由）。
// 只读扫描节点与模型属性，不重跑用户资源申报回调，不试执行 Execute 探测能力。
Status CheckCustomNodeCapabilities(const OpDescPtr &op_desc, std::vector<std::string> &custom_node_names) {
  // 仅检查最终路由到 custom store 的节点
  if (op_desc->GetOpKernelLibName() != kCustomOpKernelLibName) {
    return SUCCESS;
  }
  (void)custom_node_names.emplace_back(op_desc->GetName());
  // HCCL Custom Op（custom store + DNN_HCCL 最终路由）暂不支持
  const std::string engine_name = op_desc->GetOpEngineName();
  GE_CHK_BOOL_EXEC(engine_name != kEngineNameDnnHccl, return UNSUPPORTED,
                   "[OM2][CapabilityCheck] HCCL custom op is not supported, node:%s, op_type:%s, engine:%s, lib:%s.",
                   op_desc->GetNamePtr(), op_desc->GetTypePtr(), engine_name.c_str(),
                   op_desc->GetOpKernelLibName().c_str());
  // Python 运行实现暂不支持：生产实现中仅 PythonCustomOpAdapter 继承
  // CustomOpCapabilityProvider，provider 命中即识别为 Python 路径
  const AscendString op_type(op_desc->GetTypePtr());
  auto *const runtime_impl = CustomOpFactory::CreateOrGetCustomOp(op_type, OpBackend::kDevice, OpEngine::kCustom);
  // 实现获取失败按错误处理，不将空指针当成非 Python 放行
  GE_CHK_BOOL_EXEC(runtime_impl != nullptr, return FAILED,
                   "[OM2][CapabilityCheck] fetch custom op runtime impl failed, node:%s, op_type:%s.",
                   op_desc->GetNamePtr(), op_desc->GetTypePtr());
  GE_CHK_BOOL_EXEC(dynamic_cast<const CustomOpCapabilityProvider *>(runtime_impl) == nullptr, return UNSUPPORTED,
                   "[OM2][CapabilityCheck] python custom op offline restore and execute is not supported, "
                   "node:%s, op_type:%s.",
                   op_desc->GetNamePtr(), op_desc->GetTypePtr());
  return SUCCESS;
}

Status CheckModelCustomCapabilities(const GeModelPtr &ge_model) {
  std::vector<std::string> custom_node_names;
  const auto &graph = ge_model->GetGraph();
  if (graph != nullptr) {
    for (const auto &node : graph->GetAllNodes()) {
      GE_ASSERT_NOTNULL(node);
      const auto &op_desc = node->GetOpDesc();
      GE_ASSERT_NOTNULL(op_desc);
      GE_CHK_STATUS_RET_NOLOG(CheckCustomNodeCapabilities(op_desc, custom_node_names));
    }
  }
  // 编译期已申报的 eager Custom Op 辅流需求暂不支持；
  // 属性缺失（未统计）或统计为 0 不因本项拒绝
  int64_t eager_stream_num = 0;
  if (AttrUtils::GetInt(ge_model, ATTR_MODEL_EAGER_CUSTOM_OP_STREAM_NUM, eager_stream_num) && (eager_stream_num > 0)) {
    std::string custom_nodes;
    for (const auto &name : custom_node_names) {
      custom_nodes += name + " ";
    }
    GELOGE(UNSUPPORTED,
           "[OM2][CapabilityCheck] eager custom op attached stream is not supported, model:%s, "
           "declared_stream_num:%" PRId64 ", custom nodes:%s.",
           ge_model->GetName().c_str(), eager_stream_num, custom_nodes.c_str());
    return UNSUPPORTED;
  }
  return SUCCESS;
}

// 统一检查入口：扫描实际交付的根图/子模型（含游离子图），
// 在 Serialize、实现 SO 收集和代码生成之前失败
Status CheckCustomKernelCapabilities(const GeModelPtr &ge_model, const GeRootModelPtr &ge_root_model) {
  GE_ASSERT_NOTNULL(ge_root_model, "[OM2][CapabilityCheck] ge_root_model is nullptr");
  std::set<const GeModel *> visited_models;
  const auto check_one_model = [&visited_models](const GeModelPtr &model) -> Status {
    if ((model == nullptr) || (!visited_models.insert(model.get()).second)) {
      return SUCCESS;
    }
    return CheckModelCustomCapabilities(model);
  };
  GE_CHK_STATUS_RET_NOLOG(check_one_model(ge_model));
  for (const auto &subgraph_pair : ge_root_model->GetSubgraphInstanceNameToModel()) {
    GE_CHK_STATUS_RET_NOLOG(check_one_model(subgraph_pair.second));
  }
  return SUCCESS;
}
}  // namespace

Status Om2PackageHelper::BuildOm2ModelData(const GeModelPtr &ge_model, gert::GertModelData &model_data,
                                           const GeRootModelPtr &ge_root_model, const bool is_offline) const {
  GE_ASSERT_NOTNULL(ge_model, "[OM2] ge_model is nullptr");

  // 入口统一分配目录聚合结构（多次构建追加模型时仅首次分配）
  gert::InitGertModelData(model_data);
  gert::InitGertModelDataUnit(model_data);
  auto &unit = *model_data.models.back();
  (void)model_data.constants->constants_data.emplace_back();
  (void)model_data.variables->var_weight_data.emplace_back();
  *model_data.manifest = gert::GertModelDataManifest{};

  // Set model-level attrs for OM2 JSON compatibility
  const bool set_atc_cmdline =
      ge::AttrUtils::SetStr(*(ge_model.get()), ATTR_MODEL_ATC_CMDLINE, domi::GetContext().atc_cmdline);
  GE_CHK_BOOL_EXEC(set_atc_cmdline, GELOGE(FAILED, "[OM2] SetStr for atc_cmdline failed."); return FAILED);
  std::string opp_version;
  std::string opp_path;
  (void)PluginManager::GetOppPath(opp_path);
  const std::string version_path = opp_path + "/version.info";
  if ((!PluginManager::GetVersionFromPath(version_path, opp_version)) ||
      (!ge::AttrUtils::SetStr(*(ge_model.get()), ATTR_MODEL_OPP_VERSION, opp_version))) {
    GELOGW("[OM2] Ge model set opp version unsuccessful!");
  }

  GE_CHK_STATUS_RET(CheckCustomKernelCapabilities(ge_model, ge_root_model),
                    "[OM2] custom kernel capability check "
                    "failed, model:%s.",
                    ge_model->GetName().c_str());
  GE_ASSERT_SUCCESS(BuildCustomKernelBinaries(ge_root_model, model_data));
  GE_ASSERT_SUCCESS(BuildCustomSharedLibs(ge_root_model, model_data));
  GE_ASSERT_SUCCESS(
      BuildProgramBody(ge_model, model_data, unit, model_data.variables->var_weight_data[0], 0UL, is_offline));
  GE_ASSERT_SUCCESS(BuildKernelBinaries(ge_model, model_data));
  GE_ASSERT_SUCCESS(BuildModelMeta(ge_model, unit));
  GE_ASSERT_SUCCESS(BuildConstantsData(ge_model, unit, model_data.constants->constants_data[0], 0UL));
  GE_ASSERT_SUCCESS(BuildDebugInfo(ge_model, unit));
  GE_ASSERT_SUCCESS(BuildManifest(model_data, ge_model));

  GELOGI("[OM2] Successfully built GertModelData");
  return SUCCESS;
}

Status Om2PackageHelper::EnsureGertModelData(const GeRootModelPtr &ge_root_model) {
  GE_ASSERT_NOTNULL(ge_root_model, "[OM2] ge_root_model is nullptr");
  if (ge_root_model->GetOm2ModelData() != nullptr) {
    GELOGI("[OM2] GertModelData already attached, skip rebuilding.");
    return SUCCESS;
  }
  auto model_data = std::make_shared<gert::GertModelData>();
  Om2PackageHelper package_helper;
  const auto &root_graph = ge_root_model->GetRootGraph();
  GE_ASSERT_NOTNULL(root_graph, "[OM2] root graph is nullptr");
  bool is_unknown_shape = false;
  GE_ASSERT_SUCCESS(ge_root_model->CheckIsUnknownShape(is_unknown_shape));
  if (is_unknown_shape) {
    GE_ASSERT_SUCCESS(package_helper.BuildDynamicGertModelData(ge_root_model, *model_data));
  } else {
    const auto &name_to_model = ge_root_model->GetSubgraphInstanceNameToModel();
    const auto it = name_to_model.find(root_graph->GetName());
    GE_CHK_BOOL_EXEC(it != name_to_model.end(), return FAILED, "[OM2] Cannot find GeModel for root graph %s",
                     root_graph->GetName().c_str());
    GE_ASSERT_SUCCESS(package_helper.BuildOm2ModelData(it->second, *model_data, ge_root_model));
  }
  ge_root_model->SetOm2ModelData(std::move(model_data));
  GELOGI("[OM2] GertModelData built and attached for root graph %s", ge_root_model->GetRootGraph()->GetName().c_str());
  return SUCCESS;
}

namespace {
struct MergedKernelRecord {
  const uint8_t *data = nullptr;
  uint64_t size = 0U;
};

// Bundle 子模型间共享 kernel 池：按名去重，同名 kernel 内容必须一致
Status MergeBundleKernels(gert::GertModelData &bundle_data, gert::GertModelData &sub_data,
                          std::unordered_map<std::string, MergedKernelRecord> &merged_kernels) {
  for (auto &kernel : sub_data.kernels->binaries) {
    GE_ASSERT_NOTNULL(kernel);
    const std::string name(gert::GertGetStr(kernel->file_name));
    GE_CHK_BOOL_EXEC(!name.empty(), return PARAM_INVALID, "[OM2][Bundle] kernel name is empty.");
    const auto iter = merged_kernels.find(name);
    if (iter != merged_kernels.end()) {
      GE_CHK_BOOL_EXEC(iter->second.size == kernel->data_size, return PARAM_INVALID,
                       "[OM2][Bundle] conflicting shared kernel size, entry %s, expect %" PRIu64 ", actual %" PRIu64
                       ".",
                       name.c_str(), iter->second.size, kernel->data_size);
      GE_CHK_BOOL_EXEC(
          (kernel->data_size == 0U) || (std::memcmp(iter->second.data, kernel->data.get(), kernel->data_size) == 0),
          return PARAM_INVALID, "[OM2][Bundle] conflicting shared kernel entry %s.", name.c_str());
      continue;
    }
    (void)merged_kernels.emplace(name, MergedKernelRecord{kernel->data.get(), kernel->data_size});
    (void)bundle_data.kernels->binaries.emplace_back(std::move(kernel));
  }
  return SUCCESS;
}

Status BuildBundleManifest(gert::GertModelData &bundle_data,
                           const std::vector<std::shared_ptr<gert::GertModelData>> &sub_models) {
  auto manifest = std::make_unique<gert::GertModelDataManifest>();
  GE_ASSERT_NOTNULL(manifest);
  const auto &first_manifest = *sub_models.front()->manifest;
  manifest->atc_command = gert::GertMakeStr(first_manifest.atc_command);
  manifest->model_num = bundle_data.models.size();

  // 构造compatibility数据
  manifest->compatibility.compiler_version = gert::GertMakeStr(first_manifest.compatibility.compiler_version);
  // feature list规则：used_features 为各子模型的并集、required_executor_version 为并集中的最大版本号。
  std::string max_feature_version;
  uint32_t max_version = 0U;
  for (const auto &sub_model : sub_models) {
    for (const auto &[feature_name, feature_version] : sub_model->manifest->compatibility.used_features) {
      const char *name = gert::GertGetStr(feature_name);
      const char *version = gert::GertGetStr(feature_version);
      manifest->compatibility.used_features[gert::GertMakeStr(name)] = gert::GertMakeStr(version);
      const uint32_t version_num = gert::ParseVersion(version);
      if (version_num > max_version) {
        max_version = version_num;
        max_feature_version = version;
      }
    }
  }
  if (!max_feature_version.empty()) {
    manifest->compatibility.required_executor_version = gert::GertMakeStr(max_feature_version);
  }
  GELOGI("[OM2][Bundle] manifest built, model_num:%" PRIu64 ", used_features:%zu, required_executor_version:%s",
         manifest->model_num, manifest->compatibility.used_features.size(),
         gert::GertGetStr(manifest->compatibility.required_executor_version));
  bundle_data.manifest = std::move(manifest);
  return SUCCESS;
}

// 子模型编译期 INTERNAL 常量 file_name 固定为 constant_0，Bundle 序列化后第 i 个子模型权重文件为
// data/constants/constant_<i>，且执行器按 INTERNAL file_name 匹配数据源，组装时须重写为 Bundle 级名称
Status RewriteInternalConstFileName(const std::unique_ptr<gert::GertModelDataModel> &unit, const size_t bundle_index) {
  if ((unit == nullptr) || (unit->constants_config == nullptr)) {
    return SUCCESS;
  }
  const auto bundle_file_name = gert::FormatOm2Path("%s%zu", gert::OM2_CONSTANTS_FILE_PREFIX, bundle_index);
  for (const auto &const_meta : unit->constants_config->consts) {
    if ((const_meta != nullptr) && (std::string(gert::GertGetStr(const_meta->type)) == "INTERNAL")) {
      const_meta->file_name = gert::GertMakeStr(bundle_file_name);
    }
  }
  return SUCCESS;
}

// 与 RewriteInternalConstFileName 同理：子模型编译期变量数据块名固定为 var_weight_data_0，
// Bundle 序列化后第 i 个子模型的数据块为 data/variables/var_weight_data_<i>，且执行器按
// model_meta.var_weight_file_name 匹配数据源，组装时须把名字与数据块一并重写为 Bundle 级名称
Status RewriteVarWeightFileName(const std::unique_ptr<gert::GertModelDataModel> &unit,
                                std::unique_ptr<gert::GertModelDataFile> &var_weight_slot, const size_t bundle_index) {
  if ((unit == nullptr) || (unit->model_meta == nullptr)) {
    return SUCCESS;
  }
  const auto bundle_file_name = gert::FormatOm2Path("%s%zu", gert::OM2_VAR_WEIGHT_FILE_PREFIX, bundle_index);
  if (var_weight_slot != nullptr) {
    var_weight_slot->file_name = gert::GertMakeStr(bundle_file_name);
  }
  // 无数据块的模型 var_weight_file_name 为空，保持为空——执行器据此判定"无初始数据"
  if (unit->model_meta->var_weight_file_name != nullptr) {
    unit->model_meta->var_weight_file_name = gert::GertMakeStr(bundle_file_name);
  }
  return SUCCESS;
}
}  // namespace

Status Om2PackageHelper::AssembleBundleModelData(std::vector<std::shared_ptr<gert::GertModelData>> &sub_models,
                                                 const uint64_t global_shared_var_size,
                                                 gert::GertModelData &bundle_data) {
  GE_CHK_BOOL_EXEC(sub_models.size() > 1U, return PARAM_INVALID,
                   "[OM2][Bundle] sub_models size[%zu] should be larger than 1.", sub_models.size());
  gert::InitGertModelData(bundle_data);
  bundle_data.models.reserve(sub_models.size());
  bundle_data.constants->constants_data.reserve(sub_models.size());
  bundle_data.variables->var_weight_data.reserve(sub_models.size());
  std::unordered_map<std::string, MergedKernelRecord> merged_kernels;
  for (size_t i = 0UL; i < sub_models.size(); ++i) {
    const auto &model_data = sub_models[i];
    GE_CHK_BOOL_EXEC(model_data != nullptr, return PARAM_INVALID, "[OM2][Bundle] sub model[%zu] is null.", i);
    GE_CHK_BOOL_EXEC(model_data->manifest != nullptr, return PARAM_INVALID,
                     "[OM2][Bundle] sub model[%zu] "
                     "manifest is null.",
                     i);
    GE_CHK_BOOL_EXEC(model_data->manifest->model_num <= 1U, return PARAM_INVALID,
                     "[OM2][Bundle] sub model[%zu] is not a single model.", i);
    GE_CHK_BOOL_EXEC(model_data->models.size() == 1U, return PARAM_INVALID,
                     "[OM2][Bundle] sub model[%zu] model unit num[%zu] != 1.", i, model_data->models.size());
    GE_CHK_BOOL_EXEC(model_data->custom_ops->binaries.empty() && model_data->custom_ops->libraries.empty(),
                     return FAILED, "[OM2][Bundle] custom op binaries and shared libraries are not supported.");
    GE_ASSERT_SUCCESS(MergeBundleKernels(bundle_data, *model_data, merged_kernels));
    (void)bundle_data.models.emplace_back(std::move(model_data->models[0]));
    GE_ASSERT_SUCCESS(RewriteInternalConstFileName(bundle_data.models.back(), i));
    (void)bundle_data.constants->constants_data.emplace_back(std::move(model_data->constants->constants_data[0]));
    auto var_weight_slot = std::move(model_data->variables->var_weight_data[0]);
    GE_ASSERT_SUCCESS(RewriteVarWeightFileName(bundle_data.models.back(), var_weight_slot, i));
    (void)bundle_data.variables->var_weight_data.emplace_back(std::move(var_weight_slot));
  }
  GE_ASSERT_SUCCESS(BuildBundleManifest(bundle_data, sub_models));
  for (const auto &unit : bundle_data.models) {
    if (unit->model_meta != nullptr) {
      unit->model_meta->global_shared_var_size = global_shared_var_size;
    }
  }
  GELOGI("[OM2][Bundle] Assemble bundle model data success, model_num:%zu, global_shared_var_size:%" PRIu64 ".",
         bundle_data.models.size(), global_shared_var_size);
  return SUCCESS;
}

REGISTER_MODEL_SAVE_HELPER(OM_FORMAT_OM2, Om2PackageHelper);
}  // namespace ge
