/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "tensor_utils.h"

#include <gtest/gtest.h>
#include <cstring>
#include <memory>
#define private public
#include "common/memory/tensor_trans_utils.h"
#undef private
#include "../../../graph_metadef/depends/checker/tensor_check_utils.h"
#include "ge/ge_api_error_codes.h"
#include "graph_metadef/graph/utils/tensor_adapter.h"
#include "graph/utils/attr_utils.h"
#include "graph/ge_local_context.h"
#include "runtime/gert_api.h"
#include "depends/ascendcl/src/ascendcl_stub.h"
namespace ge {
namespace {
bool IsEqualWith(const gert::Shape &rt_shape, const ge::Shape &ge_shape) {
  if (rt_shape.GetDimNum() != ge_shape.GetDimNum()) {
    return false;
  }

  for (size_t i = 0U; i < rt_shape.GetDimNum(); ++i) {
    if (rt_shape.GetDim(i) != ge_shape.GetDim(i)) {
      return false;
    }
  }
  return true;
}
class UtTestAllocator : public Allocator {
 public:
  MemBlock *Malloc(size_t size) override {
    auto buf = std::unique_ptr<uint8_t[]>(new uint8_t[size]);
    blocks_.emplace_back(std::make_unique<MemBlock>(*this, buf.get(), size));
    bufs_.emplace_back(std::move(buf));
    return blocks_.back().get();
  }
  void Free(MemBlock *block) override {
    for (size_t i = 0U; i < blocks_.size(); ++i) {
      if (blocks_[i].get() == block) {
        blocks_.erase(blocks_.begin() + static_cast<std::ptrdiff_t>(i));
        bufs_.erase(bufs_.begin() + static_cast<std::ptrdiff_t>(i));
        return;
      }
    }
  }
  std::vector<std::unique_ptr<uint8_t[]>> bufs_;
  std::vector<std::unique_ptr<MemBlock>> blocks_;
};

class FailFirstAllocator : public UtTestAllocator {
 public:
  MemBlock *Malloc(size_t size) override {
    if (fail_) {
      fail_ = false;
      return nullptr;
    }
    return UtTestAllocator::Malloc(size);
  }

 private:
  bool fail_{true};
};

class SyncRuntimeMock : public AclRuntimeStub {
 public:
  aclError aclrtSynchronizeStream(aclrtStream stream) override {
    ++sync_calls_;
    return (stream == fail_stream_) ? ACL_ERROR_RT_INTERNAL_ERROR : ACL_SUCCESS;
  }

  aclrtStream fail_stream_{nullptr};
  size_t sync_calls_{0U};
};

class BatchCopyRuntimeMock : public AclRuntimeStub {
 public:
  aclError aclrtMemcpyBatch(void **dsts, size_t *dest_max, void **srcs, size_t *sizes, size_t num_batches,
                            aclrtMemcpyBatchAttr *attrs, size_t *attrs_indexes, size_t num_attrs,
                            size_t *fail_index) override {
    (void)dsts;
    (void)dest_max;
    (void)srcs;
    (void)sizes;
    (void)attrs;
    (void)attrs_indexes;
    (void)num_attrs;
    (void)fail_index;
    batch_count_ = num_batches;
    return result_;
  }

  aclError result_{ACL_SUCCESS};
  size_t batch_count_{0U};
};

struct HostInputFixture {
  std::vector<std::vector<uint8_t>> buffers;
  std::vector<gert::Tensor> tensors;
};

HostInputFixture MakeHostInputs(const std::vector<size_t> &sizes, uint8_t seed = 0U) {
  HostInputFixture fixture;
  for (size_t i = 0U; i < sizes.size(); ++i) {
    const size_t size = sizes[i];
    fixture.buffers.emplace_back(size);
    auto &buffer = fixture.buffers.back();
    for (size_t j = 0U; j < size; ++j) {
      buffer[j] = static_cast<uint8_t>((seed + i + j) % 251U);
    }
    gert::Shape shape;
    shape.SetDimNum(1U);
    shape.SetDim(0U, static_cast<int64_t>(size));
    gert::Tensor src;
    src.MutableOriginShape() = shape;
    src.MutableStorageShape() = shape;
    src.SetDataType(ge::DT_UINT8);
    src.SetPlacement(gert::kOnHost);
    src.SetData(gert::TensorData(buffer.data(), nullptr, size, gert::kOnHost));
    fixture.tensors.emplace_back(std::move(src));
  }
  return fixture;
}

void ExpectMergedInputs(const std::vector<gert::Tensor> &dst_tensors, const HostInputFixture &inputs) {
  ASSERT_EQ(dst_tensors.size(), inputs.tensors.size());
  ASSERT_FALSE(dst_tensors.empty());
  const auto *base = static_cast<const uint8_t *>(dst_tensors[0].GetAddr());
  size_t offset = 0U;
  for (size_t i = 0U; i < dst_tensors.size(); ++i) {
    const size_t size = inputs.buffers[i].size();
    EXPECT_EQ(dst_tensors[i].GetAddr(), base + offset);
    EXPECT_EQ(dst_tensors[i].GetPlacement(), gert::kOnDeviceHbm);
    if (size > 0U) {
      EXPECT_EQ(std::memcmp(dst_tensors[i].GetAddr(), inputs.buffers[i].data(), size), 0);
    }
    offset += (size == 0U) ? 512U : (size + 511U) / 512U * 512U;
  }
}
}  // namespace
class UtestTensorTransUtils : public testing::Test {
 protected:
  void SetUp() {}
  void TearDown() {}
};

TEST_F(UtestTensorTransUtils, TransDeviceRtTensorToHostTensor_without_value_Success) {
  //  Status TensorTransUtils::TransRtTensorToTensor(const std::vector<gert::Tensor> &srcs,
  //                                                           std::vector<Tensor> &dsts, bool with_value);
  gert::Tensor tensor0 = {{{1000, 1000, 1, 1000}, {3, 1000, 1, 1000}},  // shape
                          {ge::FORMAT_ND, ge::FORMAT_FRACTAL_NZ, {}},   // format
                          gert::kOnDeviceHbm,                           // placement
                          ge::DT_FLOAT,                                 // data type
                          nullptr};
  gert::Tensor tensor1 = {{{100, 100, 1, 100}, {3, 100, 1, 100}},   // shape
                          {ge::FORMAT_ND, ge::FORMAT_NC1HWC0, {}},  // format
                          gert::kOnDeviceHbm,                       // placement
                          ge::DT_FLOAT,                             // data type
                          nullptr};
  std::vector<gert::Tensor> srcs;
  srcs.emplace_back(std::move(tensor0));
  srcs.emplace_back(std::move(tensor1));

  std::vector<Tensor> dsts;
  EXPECT_EQ(TensorTransUtils::TransRtTensorToTensor(srcs, dsts, false), GRAPH_SUCCESS);

  EXPECT_EQ(dsts.size(), srcs.size());
  EXPECT_EQ(dsts[1].GetPlacement(), ge::kPlacementEnd);
  const auto dst_tensor_desc = dsts[1].GetTensorDesc();
  EXPECT_EQ(dst_tensor_desc.GetPlacement(), ge::kPlacementEnd);
  EXPECT_TRUE(IsEqualWith(srcs[1].GetOriginShape(), dst_tensor_desc.GetOriginShape()));
  EXPECT_TRUE(IsEqualWith(srcs[1].GetStorageShape(), dst_tensor_desc.GetShape()));
  EXPECT_EQ(srcs[1].GetOriginFormat(), dst_tensor_desc.GetOriginFormat());
  EXPECT_EQ(srcs[1].GetFormat().GetStorageFormat(), dst_tensor_desc.GetFormat());
  EXPECT_EQ(srcs[1].GetFormat().GetOriginFormat(), dst_tensor_desc.GetOriginFormat());
}

TEST_F(UtestTensorTransUtils, TransDeviceRtTensorToHostTensor_empty_rttensor_with_value_Success) {
  gert::Tensor tensor0 = {{{1000, 1000, 0, 1000}, {3, 1000, 0, 1000}},  // shape
                          {ge::FORMAT_ND, ge::FORMAT_FRACTAL_NZ, {}},   // format
                          gert::kOnDeviceHbm,                           // placement
                          ge::DT_FLOAT,                                 // data type
                          nullptr};
  std::vector<gert::Tensor> srcs;
  srcs.emplace_back(std::move(tensor0));

  std::vector<Tensor> dsts;
  EXPECT_EQ(TensorTransUtils::TransRtTensorToTensor(srcs, dsts, true), GRAPH_SUCCESS);

  EXPECT_EQ(dsts.size(), srcs.size());
  EXPECT_EQ(dsts[0].GetPlacement(), ge::kPlacementHost);
  const auto dst_tensor_desc = dsts[0].GetTensorDesc();
  EXPECT_EQ(dst_tensor_desc.GetPlacement(), ge::kPlacementHost);
  EXPECT_TRUE(IsEqualWith(srcs[0].GetOriginShape(), dst_tensor_desc.GetOriginShape()));
  EXPECT_TRUE(IsEqualWith(srcs[0].GetStorageShape(), dst_tensor_desc.GetShape()));
  EXPECT_EQ(srcs[0].GetOriginFormat(), dst_tensor_desc.GetOriginFormat());
  EXPECT_EQ(srcs[0].GetFormat().GetStorageFormat(), dst_tensor_desc.GetFormat());
  EXPECT_EQ(srcs[0].GetFormat().GetOriginFormat(), dst_tensor_desc.GetOriginFormat());
  EXPECT_EQ(dsts[0].GetTensorDesc().GetSize(), 0);
}

TEST_F(UtestTensorTransUtils, GertTensors2GeTensors) {
  std::vector<gert::Tensor> gert_tensors;
  gert_tensors.resize(2);
  TensorCheckUtils::ConstructGertTensor(gert_tensors[0]);
  TensorCheckUtils::ConstructGertTensor(gert_tensors[1]);

  std::vector<GeTensor> ge_tensors;
  ASSERT_EQ(TensorTransUtils::GertTensors2GeTensors(gert_tensors, ge_tensors), SUCCESS);
  ASSERT_EQ(ge_tensors.size(), gert_tensors.size());
  for (size_t i = 0; i < gert_tensors.size(); i++) {
    EXPECT_EQ(TensorCheckUtils::CheckGeTensorEqGertTensor(ge_tensors[i], gert_tensors[i]), SUCCESS);
  }
  ge_tensors.clear();
  gert_tensors.clear();
}

TEST_F(UtestTensorTransUtils, GertTensor2GeTensor_PreservesOriginalDescriptor) {
  GeTensorDesc original(GeShape({-1}), FORMAT_NHWC, DT_FLOAT16);
  original.SetOriginShape(GeShape({-1, -1}));
  original.SetOriginFormat(FORMAT_NHWC);
  original.SetOriginDataType(DT_FLOAT16);
  ASSERT_EQ(original.SetShapeRange({{1, 8}}), GRAPH_SUCCESS);
  ASSERT_EQ(original.SetOriginShapeRange({{1, 1}, {1, 8}}), GRAPH_SUCCESS);
  ASSERT_TRUE(AttrUtils::SetInt(original, "preserved_attribute", 7));
  GeTensor output;
  {
    gert::Tensor source;
    TensorCheckUtils::ConstructGertTensor(source, {3}, DT_INT32, FORMAT_NCHW, gert::kOnHost);
    source.MutableOriginShape() = {1, 3};
    source.SetOriginFormat(FORMAT_ND);
    GeTensor legacy_output;
    ASSERT_EQ(TensorTransUtils::GertTensor2GeTensor(source, legacy_output), SUCCESS);
    EXPECT_EQ(legacy_output.GetTensorDesc().GetOriginDataType(), DT_INT32);
    std::vector<std::pair<int64_t, int64_t>> legacy_range;
    ASSERT_EQ(legacy_output.GetTensorDesc().GetShapeRange(legacy_range), GRAPH_SUCCESS);
    EXPECT_TRUE(legacy_range.empty());
    ASSERT_EQ(TensorTransUtils::GertTensor2GeTensor(source, original, output), SUCCESS);
    EXPECT_EQ(output.GetData().GetData(), source.GetAddr());
  }
  const auto &desc = output.GetTensorDesc();
  EXPECT_EQ(desc.GetShape().GetDims(), (std::vector<int64_t>{3}));
  EXPECT_EQ(desc.GetOriginShape().GetDims(), (std::vector<int64_t>{1, 3}));
  EXPECT_EQ(desc.GetDataType(), DT_INT32);
  EXPECT_EQ(desc.GetOriginDataType(), DT_FLOAT16);
  EXPECT_EQ(desc.GetFormat(), FORMAT_NCHW);
  EXPECT_EQ(desc.GetOriginFormat(), FORMAT_ND);
  EXPECT_EQ(desc.GetPlacement(), kPlacementHost);
  std::vector<std::pair<int64_t, int64_t>> range;
  ASSERT_EQ(desc.GetShapeRange(range), GRAPH_SUCCESS);
  EXPECT_EQ(range, (std::vector<std::pair<int64_t, int64_t>>{{1, 8}}));
  range.clear();
  ASSERT_EQ(desc.GetOriginShapeRange(range), GRAPH_SUCCESS);
  EXPECT_EQ(range, (std::vector<std::pair<int64_t, int64_t>>{{1, 1}, {1, 8}}));
  int64_t attribute = 0;
  ASSERT_TRUE(AttrUtils::GetInt(desc, "preserved_attribute", attribute));
  EXPECT_EQ(attribute, 7);
  ASSERT_EQ(output.GetData().GetSize(), 3U * sizeof(int32_t));
  EXPECT_EQ(reinterpret_cast<const int32_t *>(output.GetData().GetData())[2], 2);
}

TEST_F(UtestTensorTransUtils, GertTensors2Tensors) {
  std::vector<gert::Tensor> gert_tensors;
  gert_tensors.resize(2);
  TensorCheckUtils::ConstructGertTensor(gert_tensors[0]);
  TensorCheckUtils::ConstructGertTensor(gert_tensors[1]);

  std::vector<Tensor> tensors;
  ASSERT_EQ(TensorTransUtils::GertTensors2Tensors(gert_tensors, tensors), SUCCESS);
  ASSERT_EQ(tensors.size(), gert_tensors.size());
  for (size_t i = 0; i < gert_tensors.size(); i++) {
    EXPECT_EQ(TensorCheckUtils::CheckTensorEqGertTensor(tensors[i], gert_tensors[i]), SUCCESS);
  }
  tensors.clear();
  gert_tensors.clear();
}

/*
 * 构造ge_tensor, 转换成为gert_tensor, 释放ge_tensor,
 * 校验gert_tensor的数据，表示ge_tensor释放后，gert_tensor还可以访问数据
 */
TEST_F(UtestTensorTransUtils, GeTensors2GertTensors_CheckDataAfterFreeGeTensors) {
  std::vector<GeTensor> ge_tensors;
  ge_tensors.resize(2);
  TensorCheckUtils::ConstructGeTensor(ge_tensors[0]);
  TensorCheckUtils::ConstructGeTensor(ge_tensors[1]);

  std::vector<gert::Tensor> gert_tensors;
  ASSERT_EQ(TensorTransUtils::GeTensors2GertTensors(ge_tensors, gert_tensors), SUCCESS);
  ASSERT_EQ(ge_tensors.size(), gert_tensors.size());
  for (size_t i = 0; i < gert_tensors.size(); i++) {
    EXPECT_EQ(TensorCheckUtils::CheckGeTensorEqGertTensor(ge_tensors[i], gert_tensors[i]), SUCCESS);
  }
  const auto buffer_size = ge_tensors[0].MutableData().GetSize();
  auto buffer = new (std::nothrow) uint32_t[buffer_size];
  ASSERT_NE(buffer, nullptr);
  memccpy(buffer, ge_tensors[0].MutableData().GetData(), buffer_size, buffer_size);
  ge_tensors.clear();

  // ge_tensor释放后，gert_tensor数据仍然可用，且数据正确
  auto dst_data = reinterpret_cast<uint32_t *>(gert_tensors[0].MutableTensorData().GetAddr());
  ASSERT_EQ(buffer_size, gert_tensors[0].GetSize());

  for (size_t i = 0; i < buffer_size / sizeof(uint32_t); i++) {
    EXPECT_EQ(buffer[i], dst_data[i]);
  }
  delete[] buffer;
  gert_tensors.clear();
}

/*
 * 构造ge_tensor, 转换成为gert_tensor, 释放ge_tensor
 * gert_tensor_share和gert_tensor共享数据，分别释放
 */
TEST_F(UtestTensorTransUtils, GeTensors2GertTensors_GertTensorShare) {
  std::vector<GeTensor> ge_tensors;
  ge_tensors.resize(2);
  TensorCheckUtils::ConstructGeTensor(ge_tensors[0]);
  TensorCheckUtils::ConstructGeTensor(ge_tensors[1]);

  std::vector<gert::Tensor> gert_tensors;
  ASSERT_EQ(TensorTransUtils::GeTensors2GertTensors(ge_tensors, gert_tensors), SUCCESS);
  ASSERT_EQ(ge_tensors.size(), gert_tensors.size());
  for (size_t i = 0; i < gert_tensors.size(); i++) {
    EXPECT_EQ(TensorCheckUtils::CheckGeTensorEqGertTensor(ge_tensors[i], gert_tensors[i]), SUCCESS);
  }
  const auto buffer_size = ge_tensors[0].MutableData().GetSize();
  auto buffer = new (std::nothrow) uint32_t[buffer_size];
  ASSERT_NE(buffer, nullptr);
  memccpy(buffer, ge_tensors[0].MutableData().GetData(), buffer_size, buffer_size);
  ge_tensors.clear();

  // share from
  gert::Tensor gert_tensor_share(gert_tensors[0].GetShape(), gert_tensors[0].GetFormat(),
                                 gert_tensors[0].GetDataType());
  gert_tensor_share.MutableTensorData().ShareFrom(gert_tensors[0].GetTensorData());
  gert_tensors.clear();

  // 原gert_tensor释放后，访问gert_tensor_share
  auto dst_data = reinterpret_cast<uint32_t *>(gert_tensor_share.MutableTensorData().GetAddr());
  ASSERT_EQ(buffer_size, gert_tensor_share.GetSize());

  for (size_t i = 0; i < buffer_size / sizeof(uint32_t); i++) {
    EXPECT_EQ(buffer[i], dst_data[i]);
  }
  delete[] buffer;
}

TEST_F(UtestTensorTransUtils, Tensors2GertTensors) {
  std::vector<GeTensor> ge_tensors;
  ge_tensors.resize(10);
  for (size_t i = 0U; i < ge_tensors.size(); i++) {
    TensorCheckUtils::ConstructGeTensor(ge_tensors[i]);
  }

  std::vector<Tensor> tensors;
  tensors.resize(ge_tensors.size());
  for (size_t i = 0; i < ge_tensors.size(); i++) {
    tensors[i] = TensorAdapter::AsTensor(ge_tensors[i]);
  }

  GELOGE(FAILED, "call 10 start");
  std::vector<gert::Tensor> gert_tensors;
  ASSERT_EQ(TensorTransUtils::Tensors2GertTensors(tensors, gert_tensors), SUCCESS);
  GELOGE(FAILED, "call 10 finish");

  ASSERT_EQ(tensors.size(), gert_tensors.size());
  for (size_t i = 0; i < gert_tensors.size(); i++) {
    EXPECT_EQ(TensorCheckUtils::CheckTensorEqGertTensor(tensors[i], gert_tensors[i]), SUCCESS);
  }
  ge_tensors.clear();
  tensors.clear();
  gert_tensors.clear();
}

TEST_F(UtestTensorTransUtils, AsTensorsView) {
  constexpr size_t tensor_num = 10;
  std::vector<GeTensor> ge_tensors;
  ge_tensors.resize(tensor_num);
  for (size_t i = 0U; i < ge_tensors.size(); i++) {
    TensorCheckUtils::ConstructGeTensor(ge_tensors[i]);
  }

  std::vector<Tensor> tensors;
  tensors.resize(ge_tensors.size());
  for (size_t i = 0; i < ge_tensors.size(); i++) {
    tensors[i] = TensorAdapter::AsTensor(ge_tensors[i]);
  }

  GELOGE(FAILED, "call 10 start");
  std::vector<gert::Tensor> gert_tensors;
  ASSERT_EQ(TensorTransUtils::AsTensorsView(tensors, gert_tensors), SUCCESS);
  GELOGE(FAILED, "call 10 finish");

  ASSERT_EQ(tensors.size(), gert_tensors.size());
  for (size_t i = 0; i < gert_tensors.size(); i++) {
    EXPECT_EQ(TensorCheckUtils::CheckTensorEqGertTensor(tensors[i], gert_tensors[i]), SUCCESS);
  }

  gert_tensors.clear();
  ge_tensors.clear();
  tensors.clear();
}

/*
 * device上的gert_tensor转换成host上的gert_tensor，释放device上gert_tensor，然后校验host gert_tensor数据
 * 测试host gert_tensor的share from功能
 */
TEST_F(UtestTensorTransUtils, TransGertTensorToHost_WithShareFrom) {
  gert::Tensor host_gert_tensor;
  GeTensor ge_tensor;
  gert::Tensor device_gert_tensor;
  TensorCheckUtils::ConstructGeTensor(ge_tensor);

  ASSERT_EQ(TensorTransUtils::GeTensor2GertTensor(ge_tensor, device_gert_tensor), SUCCESS);
  EXPECT_EQ(TensorCheckUtils::CheckGeTensorEqGertTensor(ge_tensor, device_gert_tensor), SUCCESS);

  ASSERT_EQ(TensorTransUtils::TransGertTensorToHost(device_gert_tensor, host_gert_tensor), SUCCESS);

  // address 64 aligned
  auto addr = host_gert_tensor.GetAddr();
  EXPECT_EQ(PtrToValue(addr) % 64, 0);

  // 释放device gert_tensor
  EXPECT_EQ(TensorCheckUtils::CheckGeTensorEqGertTensor(ge_tensor, device_gert_tensor), SUCCESS);
  device_gert_tensor.MutableTensorData().Free();

  EXPECT_EQ(TensorCheckUtils::CheckGeTensorEqGertTensorWithData(ge_tensor, host_gert_tensor), SUCCESS);

  // share from，测试两个gert_tensor可单独释放
  gert::Tensor host_gert_tensor_share(host_gert_tensor.GetShape(), host_gert_tensor.GetFormat(),
                                      host_gert_tensor.GetDataType());
  host_gert_tensor_share.MutableTensorData().ShareFrom(host_gert_tensor.GetTensorData());

  // 原始host gert_tensor释放
  host_gert_tensor.MutableTensorData().Free();

  // share出来的host_gert_tensor_share数据访问
  EXPECT_EQ(TensorCheckUtils::CheckGeTensorEqGertTensorWithData(ge_tensor, host_gert_tensor_share), SUCCESS);
}

TEST_F(UtestTensorTransUtils, GetDimsFromGertShape_Success) {
  gert::Tensor gert_tensor;
  std::initializer_list<int64_t> shape = {99, 2, 3};
  const auto exp_dims = std::vector<int64_t>(shape);
  TensorCheckUtils::ConstructGertTensor(gert_tensor, shape);

  const auto dims = TensorTransUtils::GetDimsFromGertShape(gert_tensor.GetStorageShape());
  ASSERT_EQ(exp_dims.size(), dims.size());
  for (size_t i = 0U; i < dims.size(); i++) {
    EXPECT_EQ(exp_dims.at(i), dims.at(i));
  }
}
TEST_F(UtestTensorTransUtils, ShareFromGertTensors) {
  std::initializer_list<int64_t> shape = {99, 2, 3};
  const auto exp_dims = std::vector<int64_t>(shape);
  std::vector<gert::Tensor> tensors;
  {
    gert::Tensor gert_tensor;
    TensorCheckUtils::ConstructGertTensor(gert_tensor, shape);
    tensors.emplace_back(std::move(gert_tensor));
  }
  {
    gert::Tensor gert_tensor;
    TensorCheckUtils::ConstructGertTensor(gert_tensor, shape);
    tensors.emplace_back(std::move(gert_tensor));
  }
  std::vector<gert::Tensor> share_tensors = TensorTransUtils::ShareFromGertTenosrs(tensors);
  tensors.clear();

  for (const auto &gert_tensor : tensors) {
    auto addr = PtrToPtr<void, uint8_t>(gert_tensor.GetAddr());
    auto data = reinterpret_cast<const uint32_t *>(addr);
    for (size_t i = 0; i < gert_tensor.GetSize() / sizeof(uint32_t); ++i) {
      EXPECT_EQ(data[i], i);
    }
  }
}

TEST_F(UtestTensorTransUtils, ContructRtShapeFromGeShape) {
  GeShape ge_shape;
  ge_shape.AppendDim(1);
  auto rt_shape = TensorTransUtils::ContructRtShapeFromGeShape(ge_shape);
  EXPECT_EQ(rt_shape.GetDimNum(), 1);
}

TEST_F(UtestTensorTransUtils, ContructRtShapeFromVector) {
  auto rt_shape = TensorTransUtils::ContructRtShapeFromVector({1});
  EXPECT_EQ(rt_shape.GetDimNum(), 1);
}

TEST_F(UtestTensorTransUtils, GertTensors2Tensors_Life) {
  std::vector<gert::Tensor> gert_tensors;
  gert_tensors.resize(1);
  TensorCheckUtils::ConstructGertTensor(gert_tensors[0]);

  std::vector<ge::Tensor> ge_tensors;
  Status status = TensorTransUtils::GertTensors2Tensors(gert_tensors, ge_tensors);

  EXPECT_EQ(status, SUCCESS);
  EXPECT_EQ(ge_tensors.size(), 1);

  // 测试转换后的 tensor 数据有效性
  EXPECT_EQ(ge_tensors[0].GetSize(), gert_tensors[0].GetSize());
  EXPECT_EQ(ge_tensors[0].GetDataType(), gert_tensors[0].GetDataType());

  ge_tensors.clear();
}

/*
 * 模拟 coredump 场景：AsTensorView -> GertTensors2Tensors 转换链
 * 测试场景：
 * 1. 创建 ge::Tensor a（持有数据所有权）
 * 2. 使用 AsTensorView 转换为 gert::Tensor b（只引用，不持有所有权）
 * 3. 使用 GertTensors2Tensors 转换为 ge::Tensor c（创建 output_holder 和 deleter）
 * 4. 按顺序析构 c, b, a
 *
 * 这模拟了 Session::RunGraphAsync 中的调用链，可能会触发内存问题
 */
TEST_F(UtestTensorTransUtils, AsTensorView_To_GertTensors2Tensors_DestructorOrder) {
  // 1. 创建 ge::Tensor a（使用 TensorAdapter 转换 GeTensor）
  std::vector<Tensor> a_vec;
  {
    GeTensor ge_a;
    TensorCheckUtils::ConstructGeTensor(ge_a);
    a_vec.push_back(TensorAdapter::AsTensor(ge_a));
  }

  // 2. 使用 AsTensorView 转换为 gert::Tensor b（只引用，不持有所有权）
  std::vector<gert::Tensor> b_vec;
  Status status = TensorTransUtils::AsTensorsView(a_vec, b_vec);
  EXPECT_EQ(status, SUCCESS);

  // 3. 使用 GertTensors2Tensors 转换为 ge::Tensor c（创建 output_holder 和 deleter）
  std::vector<Tensor> c_vec;
  status = TensorTransUtils::GertTensors2Tensors(b_vec, c_vec);
  EXPECT_EQ(status, SUCCESS);
  EXPECT_EQ(c_vec.size(), 1);

  // 4. 按顺序析构 c, b, a
  // 首先析构 c（这会触发 deleter，但应该不会释放 a 的内存）
  c_vec.clear();

  // 然后析构 b（AsTensorView 创建的 view，不持有所有权）
  b_vec.clear();

  // 最后析构 a_vec（此时 a 的内存才真正被释放）
  a_vec.clear();
}

/*
 * 模拟 coredump 场景：AsTensorView -> GertTensors2Tensors 转换链
 * 测试场景：
 * 1. 创建 ge::Tensor a（持有数据所有权）
 * 2. 使用 AsTensorView 转换为 gert::Tensor b（只引用，不持有所有权）
 * 3. 使用 GertTensors2Tensors 转换为 ge::Tensor c（创建 output_holder 和 deleter）
 * 4. 按顺序析构 c, b, a
 *
 * 这模拟了 Session::RunGraphAsync 中的调用链，可能会触发内存问题
 */
TEST_F(UtestTensorTransUtils, AsTensorView_To_GertTensors2Tensors_CopyOutTensor) {
  // 1. 创建 ge::Tensor a（使用 TensorAdapter 转换 GeTensor）
  std::vector<Tensor> a_vec;
  {
    GeTensor ge_a;
    TensorCheckUtils::ConstructGeTensor(ge_a);
    a_vec.push_back(TensorAdapter::AsTensor(ge_a));
  }

  // 2. 使用 AsTensorView 转换为 gert::Tensor b（只引用，不持有所有权）
  std::vector<gert::Tensor> b_vec;
  Status status = TensorTransUtils::AsTensorsView(a_vec, b_vec);
  EXPECT_EQ(status, SUCCESS);

  // 3. 使用 GertTensors2Tensors 转换为 ge::Tensor c（创建 output_holder 和 deleter）
  std::vector<Tensor> c_vec;
  status = TensorTransUtils::GertTensors2Tensors(b_vec, c_vec);
  EXPECT_EQ(status, SUCCESS);
  EXPECT_EQ(c_vec.size(), 1);

  // 4. 复制给d_vec
  auto d_vec = c_vec;

  // 5. 按顺序析构 c, b, a, d
  // 首先析构 c（这会触发 deleter，但应该不会释放 a 的内存）
  c_vec.clear();

  // 然后析构 b（AsTensorView 创建的 view，不持有所有权）
  b_vec.clear();

  // 最后析构 a_vec（此时 a 的内存才真正被释放）
  a_vec.clear();

  d_vec.clear();
}

/*
 * 模拟真实 coredump 场景：AsTensorView -> GertTensors2Tensors -> ResetData -> 析构顺序
 *
 * 关键场景（模拟 TensorFlow BuildOutputTensorInfo 的行为）：
 * 1. 创建 ge::Tensor a（持有数据所有权）
 * 2. 使用 AsTensorView 转换为 gert::Tensor b（只引用，不持有所有权）
 * 3. 使用 GertTensors2Tensors 转换为 ge::Tensor c（创建 output_holder 和 deleter）
 * 4. 调用 c.ResetData() 转移所有权（模拟 TensorFlow 的行为）
 * 5. 析构 c_vec（模拟 RunGraphAsyncCallback 结束，ge_tensors 被析构）
 * 6. 销毁 ResetData() 返回的 unique_ptr（模拟 TensorFlow Tensor 析构）
 *
 * 这个场景下，ResetData() 返回的 unique_ptr 的 deleter 会调用 output_holder->Free()
 * 如果 output_holder 持有的内存来自 AsTensorsView 创建的视图，可能会触发 use-after-free
 */
TEST_F(UtestTensorTransUtils, AsTensorView_GertTensors2Tensors_ResetData_CrashScenario) {
  // 1. 创建 ge::Tensor a（持有数据所有权）
  std::vector<Tensor> a_vec;
  {
    GeTensor ge_a;
    TensorCheckUtils::ConstructGeTensor(ge_a);
    a_vec.push_back(TensorAdapter::AsTensor(ge_a));
  }

  // 保存原始数据指针用于后续验证
  const void *original_data_ptr = a_vec[0].GetData();

  // 2. 使用 AsTensorView 转换为 gert::Tensor b（只引用，不持有所有权）
  std::vector<gert::Tensor> b_vec;
  Status status = TensorTransUtils::AsTensorsView(a_vec, b_vec);
  EXPECT_EQ(status, SUCCESS);

  // 验证 b_vec 只是指向 a 的数据（通过地址比较）
  const void *b_data_ptr = b_vec[0].GetAddr();
  EXPECT_EQ(b_data_ptr, original_data_ptr);

  // 3. 使用 GertTensors2Tensors 转换为 ge::Tensor c（创建 output_holder 和 deleter）
  std::vector<Tensor> c_vec;
  status = TensorTransUtils::GertTensors2Tensors(b_vec, c_vec);
  EXPECT_EQ(status, SUCCESS);
  EXPECT_EQ(c_vec.size(), 1);

  // 验证 c 的数据也指向相同地址（共享数据）
  const void *c_data_ptr_before_reset = c_vec[0].GetData();
  EXPECT_EQ(c_data_ptr_before_reset, original_data_ptr);

  // 4. 调用 ResetData() 转移所有权（模拟 TensorFlow BuildOutputTensorInfo 的行为）
  // 这会返回一个 unique_ptr，持有数据和 deleter
  auto unique_data_ptr = c_vec[0].ResetData();

  // 注意：ResetData() 后，c_vec[0].GetData() 仍然返回地址（aligned_addr_）
  // 但 unique_ptr 的所有权已经被转移，数据不会在 c_vec[0] 析构时被释放
  // 真正的所有权现在在 unique_data_ptr 中

  // 验证 unique_ptr 持有原始数据
  EXPECT_NE(unique_data_ptr.get(), nullptr);
  EXPECT_EQ(unique_data_ptr.get(), original_data_ptr);

  // 5. 析构 c_vec（模拟 RunGraphAsyncCallback 结束，ge_tensors 被析构）
  // 此时 c_vec 中的 Tensor 已经不再持有数据（ResetData 清空了）
  // 所以理论上不应该触发 deleter
  c_vec.clear();

  // 6. 销毁 b_vec（AsTensorView 创建的 view）
  b_vec.clear();

  // 注意：a_vec 仍然持有原始数据，所以不应该被析构
  // 但是，如果 unique_data_ptr 的 deleter 错误地释放了内存，
  // 后续访问 a_vec[0] 的数据可能会触发 coredump

  // 7. 销毁 unique_data_ptr（模拟 TensorFlow Tensor 析构）
  // 这会调用 deleter，deleter 会调用 output_holder->Free()
  // 如果 output_holder 持有的内存来自 AsTensorsView，可能会 use-after-free
  unique_data_ptr.reset();

  // 如果代码运行到这里没有 coredump，说明在这个简单场景下没有触发问题
  // 但真实场景中，内存所有权更复杂，可能触发问题

  // 最后清理 a_vec
  a_vec.clear();
}

/*
 * 更真实的场景：模拟 RunGraphAsyncCallback 和 callback 的完整流程
 *
 * 时间线：
 * 1. RunGraphAsyncCallback 创建局部变量 ge_tensors
 * 2. GertTensors2Tensors 转换 gert::Tensor → ge::Tensor，设置 deleter
 * 3. callback 被调用，接收 ge_tensors 的引用
 * 4. callback 中调用 ResetData() 转移所有权
 * 5. callback 结束，返回到 RunGraphAsyncCallback
 * 6. RunGraphAsyncCallback 结束，ge_tensors 被析构
 * 7. 之后，TensorFlow 的 unique_ptr 被析构，调用 deleter
 */
TEST_F(UtestTensorTransUtils, RunGraphAsyncCallback_FullSimulation) {
  // 模拟 RunGraphAsyncCallback 函数
  auto simulate_run_graph_async_callback = [](std::vector<ge::Tensor> &ge_tensors,
                                              std::unique_ptr<uint8_t[], Tensor::DeleteFunc> &out_data) {
    // 模拟 callback：调用 ResetData() 转移所有权
    out_data = ge_tensors[0].ResetData();
  };

  // 1. 创建输入 gert::Tensor（模拟 GE 运行时输出）
  std::vector<gert::Tensor> outputs(2);
  TensorCheckUtils::ConstructGertTensor(outputs[0]);
  TensorCheckUtils::ConstructGertTensor(outputs[1]);

  // 2. 调用模拟的 RunGraphAsyncCallback
  std::unique_ptr<uint8_t[], Tensor::DeleteFunc> tensorflow_data;
  {
    std::vector<gert::Tensor> host_outputs;
    EXPECT_EQ(TensorTransUtils::TransGertTensorsToHost(outputs, host_outputs), SUCCESS);
    std::vector<ge::Tensor> ge_tensors;
    Status status = TensorTransUtils::GertTensors2Tensors(host_outputs, ge_tensors);
    EXPECT_EQ(status, SUCCESS);
    simulate_run_graph_async_callback(ge_tensors, tensorflow_data);
  }
  // 3. 此时，ge_tensors host_outputs 已经被析构, 但 tensorflow_data 仍然持有数据和 deleter

  // 4. 销毁 outputs（AsTensorsView 创建的视图）
  outputs.clear();

  // 5. 销毁 tensorflow_data（模拟 TensorFlow Tensor 析构）
  //    这会调用 deleter，deleter 会调用 output_holder->Free()
  //    如果 output_holder 持有的内存所有权有问题，可能会触发 coredump
  tensorflow_data.reset();

  // 如果代码运行到这里没有 coredump，说明在这个场景下没有触发问题
}

TEST_F(UtestTensorTransUtils, ContructRtShapeFromShape_Success) {
  Shape ge_shape({2, 3, 4});
  auto rt_shape = TensorTransUtils::ContructRtShapeFromShape(ge_shape);
  EXPECT_EQ(rt_shape.GetDimNum(), 3U);
  EXPECT_EQ(rt_shape.GetDim(0), 2);
  EXPECT_EQ(rt_shape.GetDim(1), 3);
  EXPECT_EQ(rt_shape.GetDim(2), 4);
}

TEST_F(UtestTensorTransUtils, ContructRtShapeFromShape_Empty) {
  Shape ge_shape;
  auto rt_shape = TensorTransUtils::ContructRtShapeFromShape(ge_shape);
  EXPECT_EQ(rt_shape.GetDimNum(), 0U);
}

TEST_F(UtestTensorTransUtils, TransTensorToGertTensor_Success) {
  Tensor ge_tensor;
  TensorDesc tensor_desc(Shape({2, 3}), FORMAT_ND, DT_FLOAT);
  tensor_desc.SetOriginFormat(FORMAT_ND);
  tensor_desc.SetOriginShape(Shape({2, 3}));
  tensor_desc.SetPlacement(Placement::kPlacementHost);
  ge_tensor.SetTensorDesc(tensor_desc);

  gert::Tensor rt_tensor;
  EXPECT_EQ(TensorTransUtils::TransTensorToGertTensor(ge_tensor, rt_tensor), SUCCESS);
  EXPECT_EQ(rt_tensor.GetDataType(), DT_FLOAT);
  EXPECT_EQ(rt_tensor.GetStorageShape().GetDimNum(), 2U);
  EXPECT_EQ(rt_tensor.GetStorageShape().GetDim(0), 2);
  EXPECT_EQ(rt_tensor.GetStorageShape().GetDim(1), 3);
}

TEST_F(UtestTensorTransUtils, TransTensorToGertTensor_DevicePlacement) {
  Tensor ge_tensor;
  TensorDesc tensor_desc(Shape({1, 4}), FORMAT_NCHW, DT_FLOAT16);
  tensor_desc.SetOriginFormat(FORMAT_NCHW);
  tensor_desc.SetOriginShape(Shape({1, 4}));
  tensor_desc.SetPlacement(Placement::kPlacementDevice);
  ge_tensor.SetTensorDesc(tensor_desc);

  gert::Tensor rt_tensor;
  EXPECT_EQ(TensorTransUtils::TransTensorToGertTensor(ge_tensor, rt_tensor), SUCCESS);
  EXPECT_EQ(rt_tensor.GetDataType(), DT_FLOAT16);
  EXPECT_EQ(rt_tensor.GetPlacement(), gert::TensorPlacement::kOnDeviceHbm);
}

TEST_F(UtestTensorTransUtils, FillRtTensorDesc_Success) {
  Tensor ge_tensor;
  TensorDesc tensor_desc(Shape({2, 3}), FORMAT_ND, DT_INT32);
  tensor_desc.SetOriginFormat(FORMAT_ND);
  tensor_desc.SetOriginShape(Shape({2, 3}));
  tensor_desc.SetPlacement(Placement::kPlacementHost);
  ge_tensor.SetTensorDesc(tensor_desc);

  gert::Tensor rt_tensor;
  EXPECT_EQ(TensorTransUtils::FillRtTensorDesc(ge_tensor, rt_tensor), SUCCESS);
  EXPECT_EQ(rt_tensor.GetDataType(), DT_INT32);
  EXPECT_EQ(rt_tensor.GetStorageShape().GetDimNum(), 2U);
  EXPECT_EQ(rt_tensor.GetStorageShape().GetDim(0), 2);
  EXPECT_EQ(rt_tensor.GetStorageShape().GetDim(1), 3);
}

TEST_F(UtestTensorTransUtils, FillRtTensorDesc_DevicePlacement) {
  Tensor ge_tensor;
  TensorDesc tensor_desc(Shape({4, 5, 6}), FORMAT_NCHW, DT_FLOAT);
  tensor_desc.SetOriginFormat(FORMAT_NCHW);
  tensor_desc.SetOriginShape(Shape({4, 5, 6}));
  tensor_desc.SetPlacement(Placement::kPlacementDevice);
  ge_tensor.SetTensorDesc(tensor_desc);

  gert::Tensor rt_tensor;
  EXPECT_EQ(TensorTransUtils::FillRtTensorDesc(ge_tensor, rt_tensor), SUCCESS);
  EXPECT_EQ(rt_tensor.GetPlacement(), gert::TensorPlacement::kOnDeviceHbm);
}

TEST_F(UtestTensorTransUtils, TransHostGertTensorsToDevice_MergeSmallInputs) {
  constexpr size_t kInputNum = 10U;
  constexpr size_t kInputBytes = 100U;
  UtTestAllocator allocator;
  InputMergeCopyContext context;
  std::vector<std::vector<uint8_t>> host_data(kInputNum, std::vector<uint8_t>(kInputBytes, 0U));
  std::vector<gert::Tensor> src_tensors;
  gert::Shape shape;
  shape.SetDimNum(1U);
  shape.SetDim(0U, static_cast<int64_t>(kInputBytes));
  for (size_t i = 0U; i < kInputNum; ++i) {
    for (size_t j = 0U; j < kInputBytes; ++j) {
      host_data[i][j] = static_cast<uint8_t>((i * kInputBytes + j) % 251U);
    }
    gert::Tensor src;
    src.MutableOriginShape() = shape;
    src.MutableStorageShape() = shape;
    src.SetDataType(ge::DT_UINT8);
    src.SetPlacement(gert::kOnHost);
    src.SetData(gert::TensorData(host_data[i].data(), nullptr, kInputBytes, gert::kOnHost));
    src_tensors.emplace_back(std::move(src));
  }

  std::vector<gert::Tensor> dst_tensors;
  std::vector<MemBlock *> inputs_memblocks(kInputNum, nullptr);
  ASSERT_EQ(
      TensorTransUtils::TransHostGertTensorsToDevice(allocator, src_tensors, dst_tensors, inputs_memblocks, context),
      GRAPH_SUCCESS);
  // 合并块由上下文持有，不进入任务级Free列表
  ASSERT_EQ(allocator.blocks_.size(), 1U);
  ASSERT_EQ(dst_tensors.size(), kInputNum);
  for (const auto *block : inputs_memblocks) {
    EXPECT_EQ(block, nullptr);
  }
  const auto *base = static_cast<const uint8_t *>(dst_tensors[0].GetAddr());
  for (size_t i = 0U; i < kInputNum; ++i) {
    ASSERT_EQ(dst_tensors[i].GetPlacement(), gert::TensorPlacement::kOnDeviceHbm);
    // 与原逐条分配一致：Tensor 上记录的是对齐后的可用大小
    EXPECT_GE(dst_tensors[i].GetSize(), kInputBytes);
    // 每个输入按 512B 对齐排布
    EXPECT_EQ(dst_tensors[i].GetAddr(), base + i * 512U);
    EXPECT_EQ(std::memcmp(dst_tensors[i].GetAddr(), host_data[i].data(), kInputBytes), 0);
  }
  context.Reset();
}

TEST_F(UtestTensorTransUtils, TransHostGertTensorsToDevice_MergeWithEmptyTensor) {
  constexpr size_t kInputNum = 10U;
  constexpr size_t kInputBytes = 100U;
  UtTestAllocator allocator;
  InputMergeCopyContext context;
  std::vector<std::vector<uint8_t>> host_data(kInputNum, std::vector<uint8_t>(kInputBytes, 0U));
  std::vector<gert::Tensor> src_tensors;
  gert::Shape shape;
  shape.SetDimNum(1U);
  shape.SetDim(0U, static_cast<int64_t>(kInputBytes));
  gert::Shape empty_shape;
  empty_shape.SetDimNum(1U);
  empty_shape.SetDim(0U, 0);
  for (size_t i = 0U; i < kInputNum; ++i) {
    gert::Tensor src;
    if (i == 0U) {
      // 空 tensor 也需占一个对齐单元，否则其后输入的起始地址会退化为 32B 对齐
      src.MutableOriginShape() = empty_shape;
      src.MutableStorageShape() = empty_shape;
      src.SetDataType(ge::DT_UINT8);
      src.SetPlacement(gert::kOnHost);
      src.SetData(gert::TensorData(host_data[i].data(), nullptr, 0U, gert::kOnHost));
    } else {
      for (size_t j = 0U; j < kInputBytes; ++j) {
        host_data[i][j] = static_cast<uint8_t>((i * kInputBytes + j) % 251U);
      }
      src.MutableOriginShape() = shape;
      src.MutableStorageShape() = shape;
      src.SetDataType(ge::DT_UINT8);
      src.SetPlacement(gert::kOnHost);
      src.SetData(gert::TensorData(host_data[i].data(), nullptr, kInputBytes, gert::kOnHost));
    }
    src_tensors.emplace_back(std::move(src));
  }

  std::vector<gert::Tensor> dst_tensors;
  std::vector<MemBlock *> inputs_memblocks(kInputNum, nullptr);
  ASSERT_EQ(
      TensorTransUtils::TransHostGertTensorsToDevice(allocator, src_tensors, dst_tensors, inputs_memblocks, context),
      GRAPH_SUCCESS);
  ASSERT_EQ(allocator.blocks_.size(), 1U);
  ASSERT_EQ(dst_tensors.size(), kInputNum);
  const auto *base = static_cast<const uint8_t *>(dst_tensors[0].GetAddr());
  for (size_t i = 0U; i < kInputNum; ++i) {
    ASSERT_EQ(dst_tensors[i].GetPlacement(), gert::TensorPlacement::kOnDeviceHbm);
    // 空 tensor 之后的所有输入仍应相对 base 按 512B 对齐
    EXPECT_EQ(dst_tensors[i].GetAddr(), base + i * 512U);
  }
  for (size_t i = 1U; i < kInputNum; ++i) {
    EXPECT_EQ(std::memcmp(dst_tensors[i].GetAddr(), host_data[i].data(), kInputBytes), 0);
  }
  context.Reset();
}

TEST_F(UtestTensorTransUtils, TransHostGertTensorsToDevice_MergeLargeInputs) {
  constexpr size_t kInputNum = 8U;
  constexpr size_t kInputBytes = 200U * 1024U;  // 合计超过旧实现的1MiB上限
  UtTestAllocator allocator;
  InputMergeCopyContext context;
  std::vector<std::vector<uint8_t>> host_data(kInputNum, std::vector<uint8_t>(kInputBytes, 7U));
  std::vector<gert::Tensor> src_tensors;
  gert::Shape shape;
  shape.SetDimNum(1U);
  shape.SetDim(0U, static_cast<int64_t>(kInputBytes));
  for (size_t i = 0U; i < kInputNum; ++i) {
    gert::Tensor src;
    src.MutableOriginShape() = shape;
    src.MutableStorageShape() = shape;
    src.SetDataType(ge::DT_UINT8);
    src.SetPlacement(gert::kOnHost);
    src.SetData(gert::TensorData(host_data[i].data(), nullptr, kInputBytes, gert::kOnHost));
    src_tensors.emplace_back(std::move(src));
  }

  std::vector<gert::Tensor> dst_tensors;
  std::vector<MemBlock *> inputs_memblocks(kInputNum, nullptr);
  ASSERT_EQ(
      TensorTransUtils::TransHostGertTensorsToDevice(allocator, src_tensors, dst_tensors, inputs_memblocks, context),
      GRAPH_SUCCESS);
  ASSERT_EQ(allocator.blocks_.size(), 1U);
  for (const auto *block : inputs_memblocks) {
    EXPECT_EQ(block, nullptr);
  }
  for (size_t i = 0U; i < kInputNum; ++i) {
    EXPECT_EQ(std::memcmp(dst_tensors[i].GetAddr(), host_data[i].data(), kInputBytes), 0);
  }
  context.Reset();
}

TEST_F(UtestTensorTransUtils, TransHostGertTensorsToDevice_NoMergeWhenFewInputs) {
  constexpr size_t kInputNum = 3U;
  constexpr size_t kInputBytes = 32U;
  UtTestAllocator allocator;
  InputMergeCopyContext context;
  std::vector<std::vector<uint8_t>> host_data(kInputNum, std::vector<uint8_t>(kInputBytes, 3U));
  std::vector<gert::Tensor> src_tensors;
  gert::Shape shape;
  shape.SetDimNum(1U);
  shape.SetDim(0U, static_cast<int64_t>(kInputBytes));
  for (size_t i = 0U; i < kInputNum; ++i) {
    gert::Tensor src;
    src.MutableOriginShape() = shape;
    src.MutableStorageShape() = shape;
    src.SetDataType(ge::DT_UINT8);
    src.SetPlacement(gert::kOnHost);
    src.SetData(gert::TensorData(host_data[i].data(), nullptr, kInputBytes, gert::kOnHost));
    src_tensors.emplace_back(std::move(src));
  }

  std::vector<gert::Tensor> dst_tensors;
  std::vector<MemBlock *> inputs_memblocks(kInputNum, nullptr);
  ASSERT_EQ(
      TensorTransUtils::TransHostGertTensorsToDevice(allocator, src_tensors, dst_tensors, inputs_memblocks, context),
      GRAPH_SUCCESS);
  EXPECT_EQ(allocator.blocks_.size(), kInputNum);
  for (size_t i = 0U; i < kInputNum; ++i) {
    EXPECT_NE(inputs_memblocks[i], nullptr);
  }
}

TEST_F(UtestTensorTransUtils, TransGertTensorToHost_EmptyShape_ZeroOutputSize) {
  gert::Tensor src_tensor = {
      {{0, 0, 0, 0}, {0, 0, 0, 0}}, {ge::FORMAT_ND, ge::FORMAT_ND, {}}, gert::kOnHost, ge::DT_FLOAT, nullptr};
  gert::Tensor dst_tensor;
  EXPECT_EQ(TensorTransUtils::TransGertTensorToHost(src_tensor, dst_tensor), SUCCESS);
  EXPECT_EQ(dst_tensor.GetSize(), 0U);
}

TEST_F(UtestTensorTransUtils, InputMergeCopyContext_ReuseGrowAndReset) {
  UtTestAllocator allocator;
  InputMergeCopyContext context;
  auto inputs = MakeHostInputs(std::vector<size_t>(10U, 100U), 1U);
  std::vector<gert::Tensor> dst_tensors;
  std::vector<MemBlock *> input_blocks(inputs.tensors.size(), nullptr);
  ASSERT_EQ(
      TensorTransUtils::TransHostGertTensorsToDevice(allocator, inputs.tensors, dst_tensors, input_blocks, context),
      SUCCESS);
  ExpectMergedInputs(dst_tensors, inputs);
  ASSERT_EQ(allocator.blocks_.size(), 1U);
  for (const auto *block : input_blocks) {
    EXPECT_EQ(block, nullptr);
  }
  auto *host_buffer = context.host_buffer_.get();
  auto *device_block = context.device_block_.get();
  ASSERT_NE(host_buffer, nullptr);
  ASSERT_NE(device_block, nullptr);
  const size_t small_host_capacity = context.host_capacity_;
  const size_t small_device_capacity = context.device_capacity_;
  context.NotifyStreamSynchronized(nullptr);

  inputs = MakeHostInputs(std::vector<size_t>(8U, 200U * 1024U), 2U);
  dst_tensors.clear();
  input_blocks.assign(inputs.tensors.size(), nullptr);
  ASSERT_EQ(
      TensorTransUtils::TransHostGertTensorsToDevice(allocator, inputs.tensors, dst_tensors, input_blocks, context),
      SUCCESS);
  ExpectMergedInputs(dst_tensors, inputs);
  EXPECT_GT(context.host_capacity_, small_host_capacity);
  EXPECT_GT(context.device_capacity_, small_device_capacity);
  EXPECT_EQ(allocator.blocks_.size(), 1U);
  host_buffer = context.host_buffer_.get();
  device_block = context.device_block_.get();
  const size_t expanded_device_capacity = context.device_capacity_;
  context.NotifyStreamSynchronized(nullptr);

  inputs = MakeHostInputs(std::vector<size_t>(8U, 160U * 1024U), 3U);
  dst_tensors.clear();
  input_blocks.assign(inputs.tensors.size(), nullptr);
  ASSERT_EQ(
      TensorTransUtils::TransHostGertTensorsToDevice(allocator, inputs.tensors, dst_tensors, input_blocks, context),
      SUCCESS);
  ExpectMergedInputs(dst_tensors, inputs);
  EXPECT_EQ(context.host_buffer_.get(), host_buffer);
  EXPECT_EQ(context.device_block_.get(), device_block);
  EXPECT_EQ(context.device_capacity_, expanded_device_capacity);
  context.NotifyStreamSynchronized(nullptr);

  const size_t large_input_size = 300U * 1024U;
  inputs = MakeHostInputs({0U, large_input_size, large_input_size, large_input_size, large_input_size, large_input_size,
                           large_input_size, large_input_size},
                          4U);
  dst_tensors.clear();
  input_blocks.assign(inputs.tensors.size(), nullptr);
  ASSERT_EQ(
      TensorTransUtils::TransHostGertTensorsToDevice(allocator, inputs.tensors, dst_tensors, input_blocks, context),
      SUCCESS);
  ExpectMergedInputs(dst_tensors, inputs);
  EXPECT_NE(context.host_buffer_.get(), host_buffer);
  EXPECT_NE(context.device_block_.get(), device_block);
  EXPECT_GT(context.device_capacity_, expanded_device_capacity);
  EXPECT_EQ(allocator.blocks_.size(), 1U);
  context.NotifyStreamSynchronized(nullptr);

  context.Reset();
  EXPECT_EQ(context.host_buffer_.get(), nullptr);
  EXPECT_EQ(context.device_block_.get(), nullptr);
  EXPECT_EQ(context.host_capacity_, 0U);
  EXPECT_EQ(context.device_capacity_, 0U);
  EXPECT_TRUE(allocator.blocks_.empty());
}

TEST_F(UtestTensorTransUtils, InputMergeCopyContext_DeviceAllocationFailureFallsBack) {
  FailFirstAllocator allocator;
  InputMergeCopyContext context;
  auto inputs = MakeHostInputs(std::vector<size_t>(8U, 200U * 1024U));
  std::vector<gert::Tensor> dst_tensors;
  std::vector<MemBlock *> input_blocks(inputs.tensors.size(), nullptr);
  ASSERT_EQ(
      TensorTransUtils::TransHostGertTensorsToDevice(allocator, inputs.tensors, dst_tensors, input_blocks, context),
      SUCCESS);
  ASSERT_EQ(allocator.blocks_.size(), inputs.tensors.size());
  EXPECT_EQ(context.device_block_.get(), nullptr);
  for (size_t i = 0U; i < dst_tensors.size(); ++i) {
    ASSERT_NE(input_blocks[i], nullptr);
    EXPECT_EQ(std::memcmp(dst_tensors[i].GetAddr(), inputs.buffers[i].data(), inputs.buffers[i].size()), 0);
  }
}

TEST_F(UtestTensorTransUtils, InputMergeCopyContext_RejectsBeyondCapacity) {
  UtTestAllocator allocator;
  InputMergeCopyContext context(1UL << 20);
  auto inputs = MakeHostInputs(std::vector<size_t>(8U, 200U * 1024U));
  std::vector<gert::Tensor> dst_tensors;
  EXPECT_EQ(context.Copy(allocator, inputs.tensors, dst_tensors, context.BuildCopyPlan(inputs.tensors, false)),
            InputMergeCopyContext::CopyResult::kNotApplicable);
  EXPECT_TRUE(allocator.blocks_.empty());
  EXPECT_EQ(context.host_buffer_.get(), nullptr);
  EXPECT_EQ(context.device_block_.get(), nullptr);
}

TEST_F(UtestTensorTransUtils, InputMergeCopyContext_RejectsSizeOverflow) {
  UtTestAllocator allocator;
  InputMergeCopyContext context;
  std::vector<gert::Tensor> inputs;
  for (size_t i = 0U; i < 8U; ++i) {
    gert::Tensor src;
    src.SetData(
        gert::TensorData(reinterpret_cast<void *>(1), nullptr, std::numeric_limits<uint64_t>::max(), gert::kOnHost));
    inputs.emplace_back(std::move(src));
  }
  std::vector<gert::Tensor> dst_tensors;
  EXPECT_EQ(context.Copy(allocator, inputs, dst_tensors, context.BuildCopyPlan(inputs, false)),
            InputMergeCopyContext::CopyResult::kNotApplicable);
  EXPECT_TRUE(allocator.blocks_.empty());
}

TEST_F(UtestTensorTransUtils, InputMergeCopyContext_InstancesAreIndependent) {
  UtTestAllocator first_allocator;
  UtTestAllocator second_allocator;
  InputMergeCopyContext first_context;
  InputMergeCopyContext second_context;
  auto first_inputs = MakeHostInputs(std::vector<size_t>(8U, 200U * 1024U), 1U);
  auto second_inputs = MakeHostInputs(std::vector<size_t>(8U, 200U * 1024U), 200U);
  std::vector<gert::Tensor> first_dst;
  std::vector<gert::Tensor> second_dst;
  ASSERT_EQ(first_context.Copy(first_allocator, first_inputs.tensors, first_dst,
                               first_context.BuildCopyPlan(first_inputs.tensors, false)),
            InputMergeCopyContext::CopyResult::kSuccess);
  ASSERT_EQ(second_context.Copy(second_allocator, second_inputs.tensors, second_dst,
                                second_context.BuildCopyPlan(second_inputs.tensors, false)),
            InputMergeCopyContext::CopyResult::kSuccess);
  EXPECT_NE(first_context.host_buffer_.get(), second_context.host_buffer_.get());
  EXPECT_NE(first_context.device_block_.get(), second_context.device_block_.get());
  ExpectMergedInputs(first_dst, first_inputs);
  ExpectMergedInputs(second_dst, second_inputs);
  first_context.NotifyStreamSynchronized(nullptr);
  second_context.NotifyStreamSynchronized(nullptr);
  first_context.Reset();
  second_context.Reset();
  EXPECT_TRUE(first_allocator.blocks_.empty());
  EXPECT_TRUE(second_allocator.blocks_.empty());
}

TEST_F(UtestTensorTransUtils, InputMergeCopyContext_StreamCompletionIsBoundToPendingStream) {
  UtTestAllocator allocator;
  InputMergeCopyContext context;
  SyncRuntimeMock runtime;
  AclRuntimeStub::Install(&runtime);
  GE_MAKE_GUARD(uninstall_runtime, [&runtime]() { AclRuntimeStub::UnInstall(&runtime); });
  const aclrtStream first_stream = reinterpret_cast<aclrtStream>(1);
  const aclrtStream second_stream = reinterpret_cast<aclrtStream>(2);
  auto inputs = MakeHostInputs(std::vector<size_t>(8U, 200U * 1024U));
  std::vector<gert::Tensor> dst_tensors;
  context.SetStream(first_stream);
  ASSERT_EQ(context.Copy(allocator, inputs.tensors, dst_tensors, context.BuildCopyPlan(inputs.tensors, false)),
            InputMergeCopyContext::CopyResult::kSuccess);
  ASSERT_TRUE(context.needs_sync_);

  runtime.fail_stream_ = first_stream;
  EXPECT_EQ(context.Copy(allocator, inputs.tensors, dst_tensors, context.BuildCopyPlan(inputs.tensors, false)),
            InputMergeCopyContext::CopyResult::kFailed);
  EXPECT_FALSE(context.Synchronize());
  context.SetStream(second_stream);
  EXPECT_EQ(context.stream_, first_stream);
  context.NotifyStreamSynchronized(second_stream);
  EXPECT_TRUE(context.needs_sync_);

  runtime.fail_stream_ = nullptr;
  EXPECT_TRUE(context.Synchronize());
  EXPECT_FALSE(context.needs_sync_);
  context.SetStream(second_stream);
  EXPECT_EQ(context.stream_, second_stream);
  EXPECT_EQ(context.Copy(allocator, inputs.tensors, dst_tensors, context.BuildCopyPlan(inputs.tensors, false)),
            InputMergeCopyContext::CopyResult::kSuccess);
  context.NotifyStreamSynchronized(second_stream);
  EXPECT_FALSE(context.needs_sync_);
  context.Reset();
  EXPECT_TRUE(allocator.blocks_.empty());
}

TEST_F(UtestTensorTransUtils, InputMergeCopyContext_DirectBatchDoesNotAllocateHostBuffer) {
  UtTestAllocator allocator;
  InputMergeCopyContext context;
  auto inputs = MakeHostInputs(std::vector<size_t>(8U, 200U * 1024U));
  std::vector<gert::Tensor> dst_tensors;
  AclRuntimeStub::GetInstance()->input_mem_copy_batch_count_ = 0U;

  ASSERT_EQ(context.Copy(allocator, inputs.tensors, dst_tensors, context.BuildCopyPlan(inputs.tensors, true)),
            InputMergeCopyContext::CopyResult::kSuccess);
  EXPECT_EQ(context.host_buffer_.get(), nullptr);
  EXPECT_EQ(AclRuntimeStub::GetInstance()->input_mem_copy_batch_count_, inputs.tensors.size());
  EXPECT_EQ(allocator.blocks_.size(), 1U);
  context.NotifyStreamSynchronized(nullptr);
  EXPECT_EQ(context.Reset(), SUCCESS);
}

TEST_F(UtestTensorTransUtils, InputMergeCopyContext_BuildCopyPlanSelectsModes) {
  InputMergeCopyContext context;
  auto small_inputs = MakeHostInputs(std::vector<size_t>(8U, 200U * 1024U));
  auto tiny_inputs = MakeHostInputs(std::vector<size_t>(8U, 100U));
  auto few_inputs = MakeHostInputs(std::vector<size_t>(3U, 100U));
  auto many_small_inputs = MakeHostInputs(std::vector<size_t>(377U, 4U * 1024U));
  auto boundary_inputs = MakeHostInputs(std::vector<size_t>(128U, 64U * 1024U));
  auto threshold_inputs = MakeHostInputs(std::vector<size_t>(9U, 128U * 1024U));
  auto main_station_inputs = MakeHostInputs(std::vector<size_t>(36U, 233U * 1024U));
  auto inputs_with_empty = MakeHostInputs({0U, 128U * 1024U, 128U * 1024U, 128U * 1024U, 128U * 1024U, 128U * 1024U,
                                           128U * 1024U, 128U * 1024U, 128U * 1024U, 128U * 1024U});

  EXPECT_EQ(context.BuildCopyPlan(small_inputs.tensors, true).mode, InputMergeCopyContext::CopyMode::kMergeDirectBatch);
  EXPECT_EQ(context.BuildCopyPlan(small_inputs.tensors, false).mode, InputMergeCopyContext::CopyMode::kMergeHostPack);
  EXPECT_EQ(context.BuildCopyPlan(tiny_inputs.tensors, true).mode, InputMergeCopyContext::CopyMode::kMergeHostPack);
  EXPECT_EQ(context.BuildCopyPlan(few_inputs.tensors, true).mode, InputMergeCopyContext::CopyMode::kIndividualBatch);
  EXPECT_EQ(context.BuildCopyPlan(few_inputs.tensors, false).mode, InputMergeCopyContext::CopyMode::kIndividualMemcpy);
  EXPECT_EQ(context.BuildCopyPlan(many_small_inputs.tensors, true).mode,
            InputMergeCopyContext::CopyMode::kMergeHostPack);
  EXPECT_EQ(context.BuildCopyPlan(boundary_inputs.tensors, true).mode, InputMergeCopyContext::CopyMode::kMergeHostPack);
  EXPECT_EQ(context.BuildCopyPlan(threshold_inputs.tensors, true).mode,
            InputMergeCopyContext::CopyMode::kMergeDirectBatch);
  EXPECT_EQ(context.BuildCopyPlan(main_station_inputs.tensors, true).mode,
            InputMergeCopyContext::CopyMode::kMergeDirectBatch);
  EXPECT_EQ(context.BuildCopyPlan(inputs_with_empty.tensors, true).mode,
            InputMergeCopyContext::CopyMode::kMergeDirectBatch);
}

TEST_F(UtestTensorTransUtils, InputMergeCopyContext_UsesHostPackWhenNonEmptySegmentsAreFew) {
  UtTestAllocator allocator;
  InputMergeCopyContext context;
  auto inputs = MakeHostInputs(
      {0U, 200U * 1024U, 200U * 1024U, 200U * 1024U, 200U * 1024U, 200U * 1024U, 200U * 1024U, 200U * 1024U});
  std::vector<gert::Tensor> dst_tensors;
  AclRuntimeStub::GetInstance()->input_mem_copy_batch_count_ = 0U;

  ASSERT_EQ(context.Copy(allocator, inputs.tensors, dst_tensors, context.BuildCopyPlan(inputs.tensors, true)),
            InputMergeCopyContext::CopyResult::kSuccess);
  EXPECT_NE(context.host_buffer_.get(), nullptr);
  EXPECT_EQ(AclRuntimeStub::GetInstance()->input_mem_copy_batch_count_, 0U);
  context.NotifyStreamSynchronized(nullptr);
  EXPECT_EQ(context.Reset(), SUCCESS);
}

TEST_F(UtestTensorTransUtils, TransHostGertTensorsToDevice_DirectBatchErrorIsNotRetried) {
  const auto options = GetThreadLocalContext().GetAllGraphOptions();
  GE_MAKE_GUARD(restore_options, [&options]() { GetThreadLocalContext().SetGraphOption(options); });
  GetThreadLocalContext().SetGraphOption({{"ge.inputBatchCpy", "1"}});
  auto runtime = std::make_shared<BatchCopyRuntimeMock>();
  runtime->result_ = ACL_ERROR_RT_INTERNAL_ERROR;
  AclRuntimeStub::Install(runtime.get());
  GE_MAKE_GUARD(uninstall_runtime, [runtime]() { AclRuntimeStub::UnInstall(runtime.get()); });

  UtTestAllocator allocator;
  InputMergeCopyContext context;
  auto inputs = MakeHostInputs(std::vector<size_t>(8U, 200U * 1024U));
  std::vector<gert::Tensor> dst_tensors;
  std::vector<MemBlock *> input_blocks(inputs.tensors.size(), nullptr);

  EXPECT_EQ(
      TensorTransUtils::TransHostGertTensorsToDevice(allocator, inputs.tensors, dst_tensors, input_blocks, context),
      RT_FAILED);
  EXPECT_EQ(runtime->batch_count_, inputs.tensors.size());
  for (const auto *block : input_blocks) {
    EXPECT_EQ(block, nullptr);
  }
  runtime->result_ = ACL_ERROR_RT_FEATURE_NOT_SUPPORT;
  dst_tensors.clear();
  ASSERT_EQ(
      TensorTransUtils::TransHostGertTensorsToDevice(allocator, inputs.tensors, dst_tensors, input_blocks, context),
      SUCCESS);
  ExpectMergedInputs(dst_tensors, inputs);
  context.NotifyStreamSynchronized(nullptr);
}
}  // namespace ge
