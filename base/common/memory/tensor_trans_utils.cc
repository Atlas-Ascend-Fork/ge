/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "tensor_trans_utils.h"
#include <algorithm>
#include <cstddef>
#include "common/checker.h"
#include "framework/common/debug/ge_log.h"
#include "graph_metadef/common/ge_common/util.h"
#include "common/util/mem_utils.h"
#include "graph/utils/tensor_utils.h"
#include "graph/ge_local_context.h"
#include "graph/utils/tensor_adapter.h"
#include "acl/acl_rt.h"
#include "formats/utils/formats_trans_utils.h"
#include "common/aclrt_malloc_helper.h"
#include "graph/utils/type_utils.h"
#include "rt_error_codes.h"
#include "runtime/rt_external_base.h"

namespace ge {
namespace {
constexpr size_t kValAlignment = 64U;
constexpr uint64_t kMemAlignSize = 32U;
// 小输入合并 H2D：输入较多时可减少描述符开销，输入太少时合并收益不足以抵消额外开销
constexpr size_t kMergeInputMinNum = 8U;
constexpr size_t kDirectBatchMinBytes = 1UL << 20;
// Direct batch 的每个条目都有固定调度开销。平均输入较小时，Host 汇聚后一次 H2D 更高效。
constexpr size_t kDirectBatchMinAvgBytes = 128UL * 1024U;
// 合并后每个输入的起始地址按 512B 对齐，避免破坏对地址对齐有要求的算子
constexpr size_t kMergeInputAlignSize = 512U;

// 与 AllocDeviceMemory 保持一致的 device tensor 描述填充
void SetDeviceTensorDesc(const gert::Tensor &src, gert::Tensor &dst) {
  dst.MutableFormat() = src.GetFormat();
  dst.MutableOriginShape() = src.GetOriginShape();
  dst.MutableStorageShape() = src.GetStorageShape();
  dst.SetDataType(src.GetDataType());
  dst.SetPlacement(gert::TensorPlacement::kOnDeviceHbm);
}

using ReusableMergeLayout = InputMergeCopyContext::CopyPlan;

bool BuildReusableMergeLayout(const std::vector<gert::Tensor> &src_tensors, ReusableMergeLayout &layout) {
  const size_t input_num = src_tensors.size();
  if (input_num < kMergeInputMinNum) {
    return false;
  }
  layout.offsets.resize(input_num);
  layout.slices.resize(input_num);
  for (size_t i = 0U; i < input_num; ++i) {
    if (!gert::TensorPlacementUtils::IsOnHost(src_tensors[i].GetPlacement())) {
      return false;
    }
    const uint64_t size = src_tensors[i].GetSize();
    if (size > std::numeric_limits<size_t>::max() - kMergeInputAlignSize) {
      return false;
    }
    if (size > 0U && src_tensors[i].GetAddr() == nullptr) {
      return false;
    }
    const size_t slice = (size == 0U) ? kMergeInputAlignSize
                                      : (static_cast<size_t>(size) + kMergeInputAlignSize - 1U) / kMergeInputAlignSize *
                                            kMergeInputAlignSize;
    if (slice > std::numeric_limits<size_t>::max() - layout.total_size) {
      return false;
    }
    layout.offsets[i] = layout.total_size;
    layout.slices[i] = slice;
    layout.total_size += slice;
    if (static_cast<size_t>(size) > std::numeric_limits<size_t>::max() - layout.effective_size) {
      return false;
    }
    layout.effective_size += static_cast<size_t>(size);
    if (size > 0U) {
      ++layout.non_empty_count;
    }
  }
  return true;
}

}  // namespace

void InputMergeCopyContext::HostDeleter::operator()(uint8_t *ptr) const {
  if (ptr != nullptr) {
    (void)aclrtFreeHost(ptr);
  }
}

void InputMergeCopyContext::DeviceBlockDeleter::operator()(MemBlock *block) const {
  if (block != nullptr) {
    block->Free();
  }
}

InputMergeCopyContext::~InputMergeCopyContext() {
  (void)Reset();
}

void InputMergeCopyContext::SetStream(aclrtStream stream) {
  if (stream == stream_) {
    return;
  }
  if (!Synchronize()) {
    return;
  }
  stream_ = stream;
}

bool InputMergeCopyContext::Synchronize() {
  if (!needs_sync_) {
    return true;
  }
  const aclError ret = aclrtSynchronizeStream(stream_);
  if (ret != ACL_SUCCESS) {
    GELOGW("[InputMergeCopy] synchronize before buffer reuse failed, ret:%d", static_cast<int32_t>(ret));
    return false;
  }
  needs_sync_ = false;
  return true;
}

void InputMergeCopyContext::NotifyStreamSynchronized(aclrtStream stream) {
  if (stream == stream_) {
    needs_sync_ = false;
  }
}

Status InputMergeCopyContext::Reset() {
  if (!Synchronize()) {
    return FAILED;
  }
  device_block_.reset();
  host_buffer_.reset();
  host_capacity_ = 0U;
  device_capacity_ = 0U;
  stream_ = nullptr;
  return SUCCESS;
}

bool InputMergeCopyContext::EnsureCapacity(Allocator &allocator, size_t total_size, bool need_host_buffer) {
  HostPtr new_host{nullptr};
  if (need_host_buffer && total_size > host_capacity_) {
    void *host_addr = nullptr;
    if (AclrtMallocHost(&host_addr, total_size, GE_MODULE_NAME_U16) != ACL_SUCCESS || host_addr == nullptr) {
      return false;
    }
    new_host.reset(static_cast<uint8_t *>(host_addr));
  }
  DeviceBlockPtr new_device{nullptr};
  if (total_size > device_capacity_) {
    auto *block = allocator.Malloc(total_size);
    if (block == nullptr || block->GetAddr() == nullptr) {
      if (block != nullptr) {
        block->Free();
      }
      return false;
    }
    new_device.reset(block);
  }
  if (new_host != nullptr) {
    host_buffer_ = std::move(new_host);
    host_capacity_ = total_size;
  }
  if (new_device != nullptr) {
    device_block_ = std::move(new_device);
    device_capacity_ = total_size;
  }
  return true;
}

InputMergeCopyContext::CopyPlan InputMergeCopyContext::BuildCopyPlan(const std::vector<gert::Tensor> &src_tensors,
                                                                     bool enable_batch) const {
  CopyPlan plan;
  plan.mode = enable_batch ? CopyMode::kIndividualBatch : CopyMode::kIndividualMemcpy;
  const bool layout_valid = BuildReusableMergeLayout(src_tensors, plan);
  if (!layout_valid || plan.total_size > max_bytes_) {
    GELOGD("[InputMergeCopy] merge unavailable, reason:%s, input_num:%zu, layout_size:%zu, max_size:%zu, mode:%s",
           layout_valid ? "capacity_exceeded" : "layout_not_applicable", src_tensors.size(), plan.total_size,
           max_bytes_, enable_batch ? "individual_batch" : "individual_memcpy");
    return plan;
  }
  const size_t average_input_size = plan.non_empty_count == 0U ? 0U : plan.effective_size / plan.non_empty_count;
  const bool use_direct_batch = enable_batch && plan.effective_size > kDirectBatchMinBytes &&
                                plan.non_empty_count >= kMergeInputMinNum &&
                                average_input_size >= kDirectBatchMinAvgBytes;
  plan.mode = use_direct_batch ? CopyMode::kMergeDirectBatch : CopyMode::kMergeHostPack;
  GELOGD(
      "[InputMergeCopy] mode:%s, input_num:%zu, non_empty_num:%zu, effective_size:%zu, average_input_size:%zu, "
      "layout_size:%zu, batch_enabled:%d",
      use_direct_batch ? "direct_batch" : "host_pack", src_tensors.size(), plan.non_empty_count, plan.effective_size,
      average_input_size, plan.total_size, static_cast<int32_t>(enable_batch));
  return plan;
}

Status CopyIndividualInputs(Allocator &allocator, const std::vector<gert::Tensor> &src_tensors,
                            std::vector<gert::Tensor> &dst_tensors, std::vector<MemBlock *> &inputs_memblocks,
                            bool enable_batch) {
  MemcpyBatchParam batch;
  GE_ASSERT_RT_OK(aclrtGetDevice(&batch.device_id));
  size_t attr_idx = 0U;
  for (size_t i = 0U; i < src_tensors.size(); ++i) {
    size_t aligned_size = 0U;
    SetDeviceTensorDesc(src_tensors[i], dst_tensors[i]);
    GE_ASSERT_SUCCESS(TensorTransUtils::AllocDeviceMemory(&allocator, src_tensors[i].GetSize(), dst_tensors[i],
                                                          inputs_memblocks[i], aligned_size));
    const size_t src_size = src_tensors[i].GetSize();
    if (src_size == 0U) {
      continue;
    }
    const void *host_addr = src_tensors[i].GetAddr();
    if (enable_batch) {
      const MemcpyParam memcpy_param{dst_tensors[i].GetAddr(), aligned_size, const_cast<void *>(host_addr), src_size,
                                     attr_idx++};
      TensorTransUtils::AddMemcpyBatchParam(memcpy_param, batch);
    } else {
      GE_ASSERT_RT_OK(
          aclrtMemcpy(dst_tensors[i].GetAddr(), aligned_size, host_addr, src_size, ACL_MEMCPY_HOST_TO_DEVICE));
    }
  }
  GE_ASSERT_SUCCESS(TensorTransUtils::TryBatchMemcpy(batch));
  return SUCCESS;
}

InputMergeCopyContext::CopyResult InputMergeCopyContext::Copy(Allocator &allocator,
                                                              const std::vector<gert::Tensor> &src_tensors,
                                                              std::vector<gert::Tensor> &dst_tensors,
                                                              const CopyPlan &plan) {
  if (plan.mode != CopyMode::kMergeDirectBatch && plan.mode != CopyMode::kMergeHostPack) {
    return CopyResult::kNotApplicable;
  }
  if (!Synchronize()) {
    return CopyResult::kFailed;
  }
  const bool direct_batch = plan.mode == CopyMode::kMergeDirectBatch;
  if (!EnsureCapacity(allocator, plan.total_size, !direct_batch)) {
    return CopyResult::kNotApplicable;
  }
  uint8_t *device_base = static_cast<uint8_t *>(device_block_->GetAddr());
  dst_tensors.resize(src_tensors.size());
  if (direct_batch) {
    MemcpyBatchParam batch;
    if (aclrtGetDevice(&batch.device_id) != ACL_SUCCESS) {
      return CopyResult::kFailed;
    }
    for (size_t i = 0U; i < src_tensors.size(); ++i) {
      SetDeviceTensorDesc(src_tensors[i], dst_tensors[i]);
      dst_tensors[i].SetData(
          gert::TensorData(device_base + plan.offsets[i], nullptr, plan.slices[i], gert::kOnDeviceHbm));
      const size_t size = static_cast<size_t>(src_tensors[i].GetSize());
      if (size == 0U) {
        continue;
      }
      const MemcpyParam param{device_base + plan.offsets[i], plan.slices[i],
                              const_cast<void *>(src_tensors[i].GetAddr()), size, batch.srcs.size()};
      TensorTransUtils::AddMemcpyBatchParam(param, batch);
    }
    if (TensorTransUtils::TryBatchMemcpy(batch) != SUCCESS) {
      return CopyResult::kFailed;
    }
    needs_sync_ = true;
    return CopyResult::kSuccess;
  }
  for (size_t i = 0U; i < src_tensors.size(); ++i) {
    const size_t size = src_tensors[i].GetSize();
    if (size > 0U && memcpy_s(host_buffer_.get() + plan.offsets[i], plan.total_size - plan.offsets[i],
                              src_tensors[i].GetAddr(), size) != 0) {
      return CopyResult::kFailed;
    }
    SetDeviceTensorDesc(src_tensors[i], dst_tensors[i]);
    dst_tensors[i].SetData(
        gert::TensorData(device_base + plan.offsets[i], nullptr, plan.slices[i], gert::kOnDeviceHbm));
  }
  const aclError ret =
      aclrtMemcpy(device_base, plan.total_size, host_buffer_.get(), plan.total_size, ACL_MEMCPY_HOST_TO_DEVICE);
  if (ret != ACL_SUCCESS) {
    GELOGW("[InputMergeCopy] reusable merged H2D failed, size:%zu, ret:%d", plan.total_size, static_cast<int32_t>(ret));
    return CopyResult::kFailed;
  }
  needs_sync_ = true;
  return CopyResult::kSuccess;
}

namespace {
std::string RtTensorDescToString(const gert::Tensor &rt_tensor) {
  std::stringstream ss;
  ss << " [";
  ss << "shape:[" << formats::GertShapeToString(rt_tensor.GetShape().GetStorageShape()) << "],";
  ss << "origin_shape:[" << formats::GertShapeToString(rt_tensor.GetShape().GetOriginShape()) << "],";
  ss << "format:[" << TypeUtils::FormatToSerialString(rt_tensor.GetFormat().GetStorageFormat()) << "],";
  ss << "origin_format:[" << TypeUtils::FormatToSerialString(rt_tensor.GetFormat().GetOriginFormat()) << "],";
  ss << "dtype:[" << TypeUtils::DataTypeToSerialString(rt_tensor.GetDataType()) << "]";
  ss << "]";
  return ss.str();
}

std::string GeTensorDescToString(const GeTensorDesc &tensor_desc) {
  std::stringstream ss;
  ss << " [";
  ss << "shape:[" << formats::ShapeToString(tensor_desc.GetShape()) << "],";
  ss << "origin_shape:[" << formats::ShapeToString(tensor_desc.GetOriginShape()) << "],";
  ss << "format:[" << TypeUtils::FormatToSerialString(tensor_desc.GetFormat()) << "],";
  ss << "origin_format:[" << TypeUtils::FormatToSerialString(tensor_desc.GetOriginFormat()) << "],";
  ss << "dtype:[" << TypeUtils::DataTypeToSerialString(tensor_desc.GetDataType()) << "]";
  ss << "]";
  return ss.str();
}
template <class T>
class TensorWrapper {
  static_assert(std::is_same_v<T, ge::GeTensor>, "T must be ge::GeTensor");

 public:
  explicit TensorWrapper(std::shared_ptr<T> tensor) : tensor_(std::move(tensor)) {}

  [[nodiscard]] const std::shared_ptr<T> &GetTensor() const {
    return tensor_;
  }

  // executor not support multi thread, so same addr cannot exist in different threads
  static graphStatus Manager(gert::TensorAddress const addr, gert::TensorOperateType operate_type, void **out) {
    GE_ASSERT_NOTNULL(addr);
    if (operate_type == gert::TensorOperateType::kFreeTensor) {
      auto tensor_wrapper = reinterpret_cast<TensorWrapper<T> *>(addr);
      tensor_wrapper->Free();
      if (tensor_wrapper->GetCount() == 0U) {
        delete tensor_wrapper;
      }
      return GRAPH_SUCCESS;
    }
    if (operate_type == gert::TensorOperateType::kGetTensorAddress) {
      auto tensor_wrapper = reinterpret_cast<TensorWrapper<T> *>(addr);
      GE_ASSERT_NOTNULL(out);
      GE_ASSERT_NOTNULL(tensor_wrapper);
      GE_ASSERT_NOTNULL(tensor_wrapper->GetTensor());
      *out = PtrToPtr<uint8_t, void>(tensor_wrapper->GetTensor()->MutableData().GetData());
      return GRAPH_SUCCESS;
    }
    if (operate_type == gert::TensorOperateType::kPlusShareCount) {
      auto tensor_wrapper = reinterpret_cast<TensorWrapper<T> *>(addr);
      (void)tensor_wrapper->AddCount();
      return GRAPH_SUCCESS;
    }
    GELOGE(ge::PARAM_INVALID, "Unexpected operate type %d", static_cast<int32_t>(operate_type));
    return GRAPH_FAILED;
  }
  void Free() {
    if (GetCount() > 0U) {
      if (SubCount() == 0U) {
        tensor_ = nullptr;
      }
    }
  }
  size_t AddCount() {
    if (count_ < std::numeric_limits<size_t>::max()) {
      ++count_;
    }
    return count_;
  }
  size_t SubCount() {
    if (count_ > 0) {
      --count_;
    }
    return count_;
  }
  size_t GetCount() const {
    return count_;
  }

 private:
  std::shared_ptr<T> tensor_;
  size_t count_ = 1U;
};

std::vector<int64_t> GetDimsFromGertShape(const gert::Shape &gert_shape) {
  std::vector<int64_t> dims;
  for (size_t i = 0U; i < gert_shape.GetDimNum(); ++i) {
    (void)dims.emplace_back(gert_shape.GetDim(i));
  }
  return dims;
}

gert::Shape GetGertShapeFromDims(const SmallVector<int64_t, kDefaultDimsNum> &dims) {
  gert::Shape shape;
  shape.SetDimNum(dims.size());
  for (size_t i = 0U; i < dims.size(); i++) {
    shape.SetDim(i, dims[i]);
  }
  return shape;
}

gert::Shape GetGertShapeFromTensor(const Tensor &ge_tensor) {
  gert::Shape shape;
  shape.SetDimNum(ge_tensor.GetShapeDimNum());
  for (size_t i = 0U; i < shape.GetDimNum(); i++) {
    shape.SetDim(i, ge_tensor.GetShapeDim(i));
  }
  return shape;
}

TensorDesc GetTensorDescFromGertTensor(const gert::Tensor &gert_tensor) {
  Shape storage_shape{GetDimsFromGertShape(gert_tensor.GetStorageShape())};
  TensorDesc tensor_desc{storage_shape, gert_tensor.GetStorageFormat(), gert_tensor.GetDataType()};
  const Shape origin_shape{GetDimsFromGertShape(gert_tensor.GetOriginShape())};

  tensor_desc.SetOriginFormat(gert_tensor.GetOriginFormat());
  tensor_desc.SetOriginShape(origin_shape);
  const auto placement = gert::TensorPlacementUtils::IsOnHost(gert_tensor.GetPlacement())
                             ? ge::Placement::kPlacementHost
                             : ge::Placement::kPlacementDevice;
  tensor_desc.SetPlacement(placement);
  return tensor_desc;
}

ge::GeTensorDesc GetInnerTensorDescFromGertTensor(const gert::Tensor &gert_tensor) {
  ge::GeShape storage_shape{GetDimsFromGertShape(gert_tensor.GetStorageShape())};
  ge::GeTensorDesc tensor_desc{storage_shape, gert_tensor.GetStorageFormat(), gert_tensor.GetDataType()};
  const ge::GeShape origin_shape{GetDimsFromGertShape(gert_tensor.GetOriginShape())};

  tensor_desc.SetOriginFormat(gert_tensor.GetOriginFormat());
  tensor_desc.SetOriginShape(origin_shape);
  tensor_desc.SetOriginDataType(gert_tensor.GetDataType());
  const auto placement = gert::TensorPlacementUtils::IsOnHost(gert_tensor.GetPlacement())
                             ? ge::Placement::kPlacementHost
                             : ge::Placement::kPlacementDevice;
  tensor_desc.SetPlacement(placement);
  return tensor_desc;
}
}  // namespace

GeShape TensorTransUtils::ContructGeShapeFromRtShape(const gert::Shape &rt_shape) {
  std::vector<int64_t> dims(rt_shape.GetDimNum());
  for (size_t i = 0U; i < rt_shape.GetDimNum(); ++i) {
    dims[i] = rt_shape.GetDim(i);
  }
  return GeShape(dims);
}

gert::Shape TensorTransUtils::ContructRtShapeFromShape(const Shape &ge_shape) {
  gert::Shape rt_shape;
  rt_shape.SetDimNum(ge_shape.GetDimNum());
  for (size_t i = 0U; i < ge_shape.GetDimNum(); ++i) {
    rt_shape.SetDim(i, ge_shape.GetDim(i));
  }
  return rt_shape;
}

gert::Shape TensorTransUtils::ContructRtShapeFromGeShape(const GeShape &ge_shape) {
  gert::Shape rt_shape;
  rt_shape.SetDimNum(ge_shape.GetDimNum());
  for (size_t i = 0U; i < ge_shape.GetDimNum(); ++i) {
    rt_shape.SetDim(i, ge_shape.GetDim(i));
  }
  return rt_shape;
}

gert::Shape TensorTransUtils::ContructRtShapeFromVector(const std::vector<int64_t> &dims) {
  gert::Shape rt_shape;
  rt_shape.SetDimNum(dims.size());
  for (size_t i = 0U; i < dims.size(); ++i) {
    rt_shape.SetDim(i, dims[i]);
  }
  return rt_shape;
}

std::vector<int64_t> TensorTransUtils::GetDimsFromGertShape(const gert::Shape &gert_shape) {
  std::vector<int64_t> dims;
  dims.reserve(gert_shape.GetDimNum());
  for (size_t i = 0U; i < gert_shape.GetDimNum(); ++i) {
    (void)dims.emplace_back(gert_shape.GetDim(i));
  }
  return dims;
}

Status TensorTransUtils::TransHostGertTensorsToDevice(Allocator &allocator,
                                                      const std::vector<gert::Tensor> &src_tensors,
                                                      std::vector<gert::Tensor> &dst_tensors,
                                                      std::vector<MemBlock *> &inputs_memblocks,
                                                      InputMergeCopyContext &merge_context) {
  std::string input_batch_cpy_str;
  (void)GetThreadLocalContext().GetOption(configure_option::INPUT_BATCH_CPY, input_batch_cpy_str);
  const bool enable_input_batch_cpy = input_batch_cpy_str == "1" && src_tensors.size() > 1U;
  GE_ASSERT_TRUE(dst_tensors.empty(), "dst_tensors is not empty");
  dst_tensors.resize(src_tensors.size());
  const InputMergeCopyContext::CopyPlan copy_plan = merge_context.BuildCopyPlan(src_tensors, enable_input_batch_cpy);
  // 复用块由上下文持有，任务级Free列表只管理回退路径分配的块
  const bool merge_mode = copy_plan.mode == InputMergeCopyContext::CopyMode::kMergeDirectBatch ||
                          copy_plan.mode == InputMergeCopyContext::CopyMode::kMergeHostPack;
  if (merge_mode && inputs_memblocks.size() >= src_tensors.size()) {
    const InputMergeCopyContext::CopyResult merge_result =
        merge_context.Copy(allocator, src_tensors, dst_tensors, copy_plan);
    if (merge_result == InputMergeCopyContext::CopyResult::kFailed) {
      return RT_FAILED;
    }
    if (merge_result == InputMergeCopyContext::CopyResult::kSuccess) {
      std::fill_n(inputs_memblocks.begin(), src_tensors.size(), nullptr);
      return SUCCESS;
    }
  }
  return CopyIndividualInputs(allocator, src_tensors, dst_tensors, inputs_memblocks, enable_input_batch_cpy);
}

Status TensorTransUtils::TransTensorToGertTensor(const Tensor &tensor, gert::Tensor &rt_tensor) {
  static std::unordered_map<Placement, gert::TensorPlacement> kPlacementToRtPlacement = {
      {Placement::kPlacementDevice, gert::TensorPlacement::kOnDeviceHbm},
      {
          Placement::kPlacementHost,
          gert::TensorPlacement::kOnHost,
      },
      {Placement::kPlacementEnd, gert::TensorPlacement::kTensorPlacementEnd}};
  auto tensor_desc = tensor.GetTensorDesc();
  auto origin_shape = ContructRtShapeFromShape(tensor_desc.GetOriginShape());
  auto storage_shape = ContructRtShapeFromShape(tensor_desc.GetShape());
  rt_tensor.MutableOriginShape() = origin_shape;
  rt_tensor.MutableStorageShape() = storage_shape;
  rt_tensor.MutableFormat() =
      gert::StorageFormat(tensor_desc.GetOriginFormat(), tensor_desc.GetFormat(), gert::ExpandDimsType());
  rt_tensor.SetDataType(tensor_desc.GetDataType());
  GE_ASSERT_TRUE(tensor_desc.GetPlacement() <= Placement::kPlacementEnd);
  rt_tensor.SetPlacement(kPlacementToRtPlacement[tensor_desc.GetPlacement()]);

  GELOGD("Transformed ge_tensor %s to rt_tensor %s",
         GeTensorDescToString(TensorAdapter::TensorDesc2GeTensorDesc(tensor_desc)).c_str(),
         RtTensorDescToString(rt_tensor).c_str());
  return SUCCESS;
}
Status TensorTransUtils::HostTensorToDeviceGertTensor(ge::Allocator *allocator, const void *src_tensor_addr,
                                                      uint64_t src_tensor_length, gert::Tensor &dst_tensor,
                                                      MemBlock *&mem_block_to_keep) {
  size_t dst_aligned_size = 0;
  GE_ASSERT_SUCCESS(AllocDeviceMemory(allocator, src_tensor_length, dst_tensor, mem_block_to_keep, dst_aligned_size));

  if (src_tensor_length <= 0U) {
    return SUCCESS;
  }
  GE_ASSERT_RT_OK(aclrtMemcpy(dst_tensor.GetAddr(), dst_aligned_size, src_tensor_addr, src_tensor_length,
                              ACL_MEMCPY_HOST_TO_DEVICE));
  GELOGD("Call aclrtMemcpy success, dst_tensor %p, dst_aligned_size %zu, src_tensor_addr %p, src_tensor_length %zu",
         dst_tensor.GetAddr(), dst_aligned_size, src_tensor_addr, src_tensor_length);
  return SUCCESS;
}

GeTensor TensorTransUtils::TransRtTensorToGeTensor(const gert::Tensor &input) {
  static std::unordered_map<gert::TensorPlacement, Placement> kRtPlacementToPlacement = {
      {gert::TensorPlacement::kOnDeviceHbm, Placement::kPlacementDevice},
      {gert::TensorPlacement::kOnDeviceP2p, Placement::kPlacementDevice},
      {gert::TensorPlacement::kOnHost, Placement::kPlacementHost},
      {gert::TensorPlacement::kFollowing, Placement::kPlacementHost},
      {gert::TensorPlacement::kTensorPlacementEnd, Placement::kPlacementEnd}};
  auto shape = ContructGeShapeFromRtShape(input.GetShape().GetStorageShape());
  auto origin_shape = ContructGeShapeFromRtShape(input.GetShape().GetOriginShape());

  GeTensorDesc tensor_desc(shape, input.GetFormat().GetStorageFormat(), input.GetDataType());
  tensor_desc.SetOriginShape(origin_shape);
  tensor_desc.SetOriginFormat(input.GetFormat().GetOriginFormat());
  tensor_desc.SetOriginDataType(input.GetDataType());
  GE_ASSERT_TRUE(input.GetPlacement() <= gert::TensorPlacement::kTensorPlacementEnd);
  tensor_desc.SetPlacement(kRtPlacementToPlacement[input.GetPlacement()]);
  GELOGD("Transformed rt_tensor %s to ge_tensor %s", RtTensorDescToString(input).c_str(),
         GeTensorDescToString(tensor_desc).c_str());
  return GeTensor(tensor_desc);
}

Status TensorTransUtils::TransRtTensorToGeTensor(const gert::Tensor &src, GeTensor &dst) {
  static std::unordered_map<gert::TensorPlacement, Placement> kRtPlacementToPlacement = {
      {gert::TensorPlacement::kOnDeviceHbm, Placement::kPlacementDevice},
      {gert::TensorPlacement::kOnDeviceP2p, Placement::kPlacementDevice},
      {gert::TensorPlacement::kOnHost, Placement::kPlacementHost},
      {gert::TensorPlacement::kFollowing, Placement::kPlacementHost},
      {gert::TensorPlacement::kTensorPlacementEnd, Placement::kPlacementEnd}};
  auto shape = ContructGeShapeFromRtShape(src.GetShape().GetStorageShape());
  auto origin_shape = ContructGeShapeFromRtShape(src.GetShape().GetOriginShape());
  dst.ClearData();
  auto &tensor_desc = dst.MutableTensorDesc();
  tensor_desc.SetShape(shape);
  tensor_desc.SetFormat(src.GetFormat().GetStorageFormat());
  tensor_desc.SetDataType(src.GetDataType());
  tensor_desc.SetOriginShape(origin_shape);
  tensor_desc.SetOriginFormat(src.GetFormat().GetOriginFormat());
  tensor_desc.SetOriginDataType(src.GetDataType());
  GE_ASSERT_TRUE(src.GetPlacement() <= gert::TensorPlacement::kTensorPlacementEnd);
  tensor_desc.SetPlacement(kRtPlacementToPlacement[src.GetPlacement()]);
  GELOGD("Transformed rt_tensor %s to ge_tensor %s", RtTensorDescToString(src).c_str(),
         GeTensorDescToString(tensor_desc).c_str());
  return SUCCESS;
}

Status TensorTransUtils::TransRtTensorToTensor(const std::vector<gert::Tensor> &srcs, std::vector<Tensor> &dsts,
                                               bool with_value) {
  dsts.resize(srcs.size());
  for (size_t i = 0U; i < srcs.size(); ++i) {
    auto &rt_tensor = srcs[i];
    GELOGD("Transformed rt_tensor %s to ge_tensor", RtTensorDescToString(rt_tensor).c_str());
    auto shape = ContructGeShapeFromRtShape(rt_tensor.GetShape().GetStorageShape());
    auto ge_tensor = TransRtTensorToGeTensor(rt_tensor);
    if (with_value) {
      if (!shape.IsEmptyTensor()) {
        int64_t output_size = -1;
        GE_ASSERT_SUCCESS((TensorUtils::CalcTensorMemSize(shape, rt_tensor.GetFormat().GetStorageFormat(),
                                                          rt_tensor.GetDataType(), output_size)));
        GE_ASSERT_TRUE(output_size > 0L);
        const auto aligned_ptr = MakeShared<AlignedPtr>(output_size, kValAlignment);
        GE_CHECK_NOTNULL(aligned_ptr);
        auto data_buf = aligned_ptr->MutableGet();
        GE_CHECK_NOTNULL(data_buf);
        GE_CHK_ACL_RET(aclrtMemcpy(data_buf, static_cast<uint64_t>(output_size), rt_tensor.GetAddr(),
                                   static_cast<uint64_t>(output_size), ACL_MEMCPY_DEVICE_TO_HOST));
        ge_tensor.SetData(aligned_ptr, static_cast<size_t>(output_size));
      } else {
        GE_ASSERT_GRAPH_SUCCESS(ge_tensor.SetData(nullptr, 0));
      }
      ge_tensor.MutableTensorDesc().SetPlacement(Placement::kPlacementHost);
    } else {
      ge_tensor.ClearData();
      ge_tensor.MutableTensorDesc().SetPlacement(Placement::kPlacementEnd);
    }
    dsts[i] = TensorAdapter::AsTensor(ge_tensor);
  }
  return SUCCESS;
}

// gert::Tensor -> GeTensor
Status TensorTransUtils::GertTensor2GeTensor(const gert::Tensor &gert_tensor, GeTensor &ge_tensor) {
  ge_tensor.SetTensorDesc(GetInnerTensorDescFromGertTensor(gert_tensor));
  auto tensor_data_holder = ge::MakeShared<gert::TensorData>();
  GE_ASSERT_NOTNULL(tensor_data_holder);
  GE_ASSERT_SUCCESS(tensor_data_holder->ShareFrom(gert_tensor.GetTensorData()));
  const auto deleter = [tensor_data_holder](const uint8_t *data) {
    (void)data;
    tensor_data_holder->Free();
  };
  const uint8_t *const addr = ge::PtrToPtr<void, uint8_t>(gert_tensor.GetAddr());
  GE_ASSERT_GRAPH_SUCCESS(ge_tensor.SetData(const_cast<uint8_t *>(addr), gert_tensor.GetSize(), deleter));
  return SUCCESS;
}

Status TensorTransUtils::GertTensor2GeTensor(const gert::Tensor &gert_tensor, const GeTensorDesc &original_desc,
                                             GeTensor &ge_tensor) {
  GeTensorDesc merged(original_desc);
  GE_CHK_STATUS_RET_NOLOG(GertTensor2GeTensor(gert_tensor, ge_tensor));
  const auto &actual = ge_tensor.GetTensorDesc();
  merged.SetShape(actual.GetShape());
  merged.SetOriginShape(actual.GetOriginShape());
  merged.SetDataType(actual.GetDataType());
  merged.SetFormat(actual.GetFormat());
  merged.SetOriginFormat(actual.GetOriginFormat());
  merged.SetPlacement(actual.GetPlacement());
  ge_tensor.SetTensorDesc(merged);
  return SUCCESS;
}

Status TensorTransUtils::GertTensors2GeTensors(const std::vector<gert::Tensor> &gert_tensors,
                                               std::vector<GeTensor> &ge_tensors) {
  GE_ASSERT_TRUE(ge_tensors.empty());
  ge_tensors.reserve(gert_tensors.size());
  for (const auto &gert_tensor : gert_tensors) {
    GeTensor ge_tensor;
    GE_ASSERT_SUCCESS(GertTensor2GeTensor(gert_tensor, ge_tensor));
    (void)ge_tensors.emplace_back(std::move(ge_tensor));
  }
  return SUCCESS;
}

// gert::Tensor -> Tensor
Status TensorTransUtils::GertTensor2Tensor(const gert::Tensor &gert_tensor, Tensor &ge_tensor) {
  (void)ge_tensor.SetTensorDesc(GetTensorDescFromGertTensor(gert_tensor));
  auto output_holder = ge::MakeShared<gert::TensorData>();
  GE_ASSERT_NOTNULL(output_holder);
  GE_ASSERT_SUCCESS(output_holder->ShareFrom(gert_tensor.GetTensorData()));
  const auto deleter = [output_holder](const uint8_t *const data) {
    (void)data;
    output_holder->Free();
  };
  const uint8_t *const addr = ge::PtrToPtr<void, uint8_t>(gert_tensor.GetAddr());
  GE_ASSERT_GRAPH_SUCCESS(ge_tensor.SetData(const_cast<uint8_t *>(addr), gert_tensor.GetSize(), deleter));
  return SUCCESS;
}

Status TensorTransUtils::GertTensors2Tensors(const std::vector<gert::Tensor> &gert_tensors,
                                             std::vector<Tensor> &ge_tensors) {
  ge_tensors.resize(gert_tensors.size());
  for (size_t i = 0U; i < gert_tensors.size(); ++i) {
    GE_ASSERT_SUCCESS(GertTensor2Tensor(gert_tensors[i], ge_tensors[i]));
  }
  return SUCCESS;
}

// GeTensor -> gert::Tensor
Status TensorTransUtils::GeTensor2GertTensor(const GeTensor &ge_tensor, gert::Tensor &gert_tensor) {
  const GeTensorDesc &tensor_desc = ge_tensor.GetTensorDesc();
  if (tensor_desc.IsOriginShapeInitialized()) {
    gert_tensor.MutableOriginShape() = GetGertShapeFromDims(tensor_desc.GetOriginShape().GetMutableDims());
  } else {
    gert_tensor.MutableOriginShape() = GetGertShapeFromDims(tensor_desc.GetShape().GetMutableDims());
  }
  gert_tensor.MutableStorageShape() = GetGertShapeFromDims(tensor_desc.GetShape().GetMutableDims());
  gert_tensor.SetDataType(tensor_desc.GetDataType());
  gert_tensor.SetOriginFormat(tensor_desc.GetOriginFormat());
  gert_tensor.SetStorageFormat(tensor_desc.GetFormat());

  const auto placement = tensor_desc.GetPlacement();
  const auto rt_placement =
      placement == ge::kPlacementHost ? gert::TensorPlacement::kOnHost : gert::TensorPlacement::kOnDeviceHbm;
  gert_tensor.SetPlacement(rt_placement);

  auto tensor_copy = ge::MakeShared<ge::GeTensor>();
  GE_ASSERT_NOTNULL(tensor_copy);
  TensorUtils::ShareTensor(ge_tensor, *tensor_copy);

  auto tensor_wrapper = new (std::nothrow) TensorWrapper(tensor_copy);
  GE_ASSERT_NOTNULL(tensor_wrapper);
  GE_DISMISSABLE_GUARD(free_if_failed, [tensor_wrapper]() { delete tensor_wrapper; });
  GE_ASSERT_GRAPH_SUCCESS(gert_tensor.MutableTensorData().SetAddr(reinterpret_cast<void *>(tensor_wrapper),
                                                                  &TensorWrapper<GeTensor>::Manager));
  gert_tensor.MutableTensorData().SetSize(ge_tensor.GetData().size());
  GE_DISMISS_GUARD(free_if_failed);
  return SUCCESS;
}

Status TensorTransUtils::GeTensors2GertTensors(const std::vector<GeTensor> &ge_tensors,
                                               std::vector<gert::Tensor> &gert_tensors) {
  gert_tensors.resize(ge_tensors.size());
  for (size_t i = 0U; i < ge_tensors.size(); ++i) {
    GE_ASSERT_SUCCESS(GeTensor2GertTensor(ge_tensors[i], gert_tensors[i]));
  }
  return SUCCESS;
}

// Tensor -> gert::Tensor
Status TensorTransUtils::Tensor2GertTensor(const Tensor &ge_tensor, gert::Tensor &gert_tensor) {
  return GeTensor2GertTensor(ge::TensorAdapter::AsGeTensor(ge_tensor), gert_tensor);
}

Status TensorTransUtils::Tensors2GertTensors(const std::vector<Tensor> &ge_tensors,
                                             std::vector<gert::Tensor> &gert_tensors) {
  gert_tensors.resize(ge_tensors.size());
  for (size_t i = 0U; i < ge_tensors.size(); ++i) {
    GE_ASSERT_SUCCESS(Tensor2GertTensor(ge_tensors[i], gert_tensors[i]));
  }
  return SUCCESS;
}

// Tensor -> gert::Tensor
Status TensorTransUtils::AsTensorView(const Tensor &ge_tensor, gert::Tensor &tensor_view) {
  tensor_view.MutableOriginShape() = GetGertShapeFromTensor(ge_tensor);
  tensor_view.MutableStorageShape() = tensor_view.GetOriginShape();
  tensor_view.SetDataType(ge_tensor.GetDataType());
  tensor_view.SetOriginFormat(ge_tensor.GetOriginFormat());
  tensor_view.SetStorageFormat(ge_tensor.GetFormat());

  const auto placement = ge_tensor.GetPlacement();
  const auto rt_placement =
      placement == ge::kPlacementHost ? gert::TensorPlacement::kOnHost : gert::TensorPlacement::kOnDeviceHbm;
  tensor_view.SetPlacement(rt_placement);
  GE_ASSERT_GRAPH_SUCCESS(tensor_view.MutableTensorData().SetAddr(ge_tensor.GetData(), nullptr));
  tensor_view.MutableTensorData().SetSize(ge_tensor.GetSize());
  return SUCCESS;
}

Status TensorTransUtils::AsTensorsView(const std::vector<Tensor> &ge_tensors, std::vector<gert::Tensor> &tensors_view) {
  tensors_view.resize(ge_tensors.size());
  for (size_t i = 0U; i < ge_tensors.size(); ++i) {
    GE_ASSERT_SUCCESS(AsTensorView(ge_tensors[i], tensors_view[i]));
  }
  return SUCCESS;
}

Status TensorTransUtils::TransGertTensorToHost(const gert::Tensor &device_tensor, gert::Tensor &host_tensor) {
  // shape, format, data type
  host_tensor.MutableFormat() = device_tensor.GetFormat();
  host_tensor.SetDataType(device_tensor.GetDataType());
  host_tensor.MutableOriginShape() = device_tensor.GetOriginShape();
  host_tensor.MutableStorageShape() = device_tensor.GetStorageShape();
  host_tensor.MutableTensorData().SetPlacement(gert::TensorPlacement::kOnHost);

  const auto shape = ContructGeShapeFromRtShape(device_tensor.GetShape().GetStorageShape());
  int64_t output_size = -1;
  if (device_tensor.GetDataType() == DT_STRING) {
    output_size = static_cast<int64_t>(device_tensor.GetSize());
  } else {
    GE_ASSERT_SUCCESS((TensorUtils::CalcTensorMemSize(shape, device_tensor.GetFormat().GetStorageFormat(),
                                                      device_tensor.GetDataType(), output_size)));
  }
  GE_CHECK_GE(output_size, 0L);
  if (output_size > 0L) {
    auto aligned_ptr = MakeShared<AlignedPtr>(output_size, kValAlignment);
    GE_CHECK_NOTNULL(aligned_ptr);
    auto data_buf = aligned_ptr->MutableGet();
    GE_CHECK_NOTNULL(data_buf);
    GE_CHK_ACL_RET(aclrtMemcpy(data_buf, static_cast<uint64_t>(output_size), device_tensor.GetAddr(),
                               static_cast<uint64_t>(output_size), ACL_MEMCPY_DEVICE_TO_HOST));

    // 创建 GeTensor 来持有数据，并使用 TensorWrapper 管理生命周期
    auto ge_tensor = ge::MakeShared<GeTensor>();
    GE_ASSERT_NOTNULL(ge_tensor);
    ge_tensor->SetData(aligned_ptr, static_cast<size_t>(output_size));

    auto tensor_wrapper = new (std::nothrow) TensorWrapper<GeTensor>(ge_tensor);
    GE_ASSERT_NOTNULL(tensor_wrapper);
    GE_DISMISSABLE_GUARD(free_if_failed, [tensor_wrapper]() { delete tensor_wrapper; });
    GE_ASSERT_GRAPH_SUCCESS(host_tensor.MutableTensorData().SetAddr(reinterpret_cast<void *>(tensor_wrapper),
                                                                    &TensorWrapper<GeTensor>::Manager));
    host_tensor.MutableTensorData().SetSize(static_cast<size_t>(output_size));
    GE_DISMISS_GUARD(free_if_failed);
  } else {
    (void)host_tensor.MutableTensorData().SetAddr(nullptr, nullptr);
    host_tensor.MutableTensorData().SetSize(0);
  }
  return SUCCESS;
}

Status TensorTransUtils::TransGertTensorsToHost(const std::vector<gert::Tensor> &device_tensors,
                                                std::vector<gert::Tensor> &host_tensors) {
  host_tensors.reserve(device_tensors.size());
  for (const auto &src : device_tensors) {
    gert::Tensor dst;
    GE_ASSERT_SUCCESS(TransGertTensorToHost(src, dst));
    host_tensors.emplace_back(std::move(dst));
  }
  return SUCCESS;
}

std::vector<gert::Tensor> TensorTransUtils::ShareFromGertTenosrs(const std::vector<gert::Tensor> &gert_tensors) {
  std::vector<gert::Tensor> ret;
  ret.reserve(gert_tensors.size());
  for (const auto &tensor : gert_tensors) {
    gert::Tensor ret_tensor(tensor.GetShape(), tensor.GetFormat(), tensor.GetDataType());
    (void)ret_tensor.MutableTensorData().ShareFrom(tensor.GetTensorData());
    (void)ret.emplace_back(std::move(ret_tensor));
  }
  return ret;
}

void TensorTransUtils::AddMemcpyBatchParam(const MemcpyParam &param, MemcpyBatchParam &memcpy_batch_params) {
  aclrtMemcpyBatchAttr attr;
  // 仅支持H2D
  attr.srcLoc.type = ACL_MEM_LOCATION_TYPE_HOST;
  attr.dstLoc.type = ACL_MEM_LOCATION_TYPE_DEVICE;
  attr.dstLoc.id = static_cast<uint32_t>(memcpy_batch_params.device_id);
  attr.srcLoc.id = 0;
  std::fill(std::begin(attr.rsv), std::end(attr.rsv), 0);

  (void)memcpy_batch_params.dsts.emplace_back(param.dst);
  (void)memcpy_batch_params.dst_aligned_sizes.emplace_back(param.dst_aligned_size);
  (void)memcpy_batch_params.srcs.emplace_back(param.src);
  (void)memcpy_batch_params.src_sizes.emplace_back(param.src_size);
  (void)memcpy_batch_params.attrs.emplace_back(attr);
  (void)memcpy_batch_params.attr_idxs.emplace_back(param.idx);
}

Status TensorTransUtils::TryBatchMemcpy(MemcpyBatchParam &args) {
  if (args.dsts.empty()) {
    GELOGI("No need to batch memcpy");
    return SUCCESS;
  }
  if (args.dsts.size() == 1) {
    GELOGW("The switch of input_batch_cpy is open but only one input remains, not enable batch memcpy");
    GE_ASSERT_TRUE(args.dst_aligned_sizes.size() == 1);
    return static_cast<Status>(aclrtMemcpy(args.dsts[0], args.dst_aligned_sizes[0], args.srcs[0], args.src_sizes[0],
                                           ACL_MEMCPY_HOST_TO_DEVICE));
  }
  GELOGD("Prepare batch memcpy, items:%zu", args.srcs.size());
  size_t fail_idx = std::numeric_limits<size_t>::max();
  const aclError ret = aclrtMemcpyBatch(
      const_cast<void **>(args.dsts.data()), const_cast<size_t *>(args.dst_aligned_sizes.data()),
      const_cast<void **>(args.srcs.data()), const_cast<size_t *>(args.src_sizes.data()), args.srcs.size(),
      args.attrs.data(), const_cast<size_t *>(args.attr_idxs.data()), args.attrs.size(), &fail_idx);
  if (ret == ACL_ERROR_RT_FEATURE_NOT_SUPPORT) {
    GELOGW("Batch memcpy not supported, ret=%d, fallback to individual memcpy.", ret);
    for (size_t i = 0; i < args.srcs.size(); ++i) {
      GE_ASSERT_RT_OK(aclrtMemcpy(args.dsts[i], args.dst_aligned_sizes[i], args.srcs[i], args.src_sizes[i],
                                  ACL_MEMCPY_HOST_TO_DEVICE));
    }
    GELOGI("Fallback individual memcpy completed successfully for %zu items", args.dsts.size());
    return SUCCESS;
  }

  if (ret != ACL_SUCCESS) {
    GELOGE(RT_FAILED, "Batch memcpy failed, ret=%d, failed index=%zu", ret, fail_idx);
    return RT_FAILED;
  }

  GELOGI("Batch memcpy success for %zu items", args.dsts.size());
  return SUCCESS;
}

Status TensorTransUtils::FillRtTensorDesc(const Tensor &src_tensor, gert::Tensor &dst_tensor) {
  static const std::unordered_map<Placement, gert::TensorPlacement> kPlacementToRtPlacement = {
      {Placement::kPlacementDevice, gert::TensorPlacement::kOnDeviceHbm},
      {Placement::kPlacementHost, gert::TensorPlacement::kOnHost},
      {Placement::kPlacementEnd, gert::TensorPlacement::kTensorPlacementEnd}};

  auto tensor_desc = src_tensor.GetTensorDesc();
  auto origin_shape = ContructRtShapeFromShape(tensor_desc.GetOriginShape());
  auto storage_shape = ContructRtShapeFromShape(tensor_desc.GetShape());
  dst_tensor.MutableOriginShape() = origin_shape;
  dst_tensor.MutableStorageShape() = storage_shape;
  dst_tensor.MutableFormat() =
      gert::StorageFormat(tensor_desc.GetOriginFormat(), tensor_desc.GetFormat(), gert::ExpandDimsType());
  dst_tensor.SetDataType(tensor_desc.GetDataType());
  GE_ASSERT_TRUE(tensor_desc.GetPlacement() <= Placement::kPlacementEnd);
  dst_tensor.SetPlacement(kPlacementToRtPlacement.at(tensor_desc.GetPlacement()));
  GELOGD("FillRtTensorDesc src_tensor %s dst_tensor %s",
         GeTensorDescToString(TensorAdapter::TensorDesc2GeTensorDesc(tensor_desc)).c_str(),
         RtTensorDescToString(dst_tensor).c_str());
  return SUCCESS;
}

Status TensorTransUtils::AllocDeviceMemory(ge::Allocator *allocator, uint64_t src_tensor_length,
                                           gert::Tensor &dst_tensor, MemBlock *&mem_block_to_keep,
                                           size_t &dst_aligned_size) {
  GE_CHECK_LE(src_tensor_length, std::numeric_limits<uint64_t>::max() - (kMemAlignSize * 2U));
  dst_aligned_size = ((src_tensor_length + (kMemAlignSize * 2U) - 1U) / kMemAlignSize) * kMemAlignSize;
  auto mem_block = allocator->Malloc(dst_aligned_size);
  GE_ASSERT_NOTNULL(mem_block);
  GE_ASSERT_NOTNULL(mem_block->GetAddr(), "malloc failed, tensor size=%zu", dst_aligned_size);
  mem_block_to_keep = mem_block;

  dst_tensor.SetData(gert::TensorData{mem_block->GetAddr(), nullptr, mem_block->GetSize(), gert::kOnDeviceHbm});
  return SUCCESS;
}
}  // namespace ge
