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
#include <gtest/gtest.h>
#include <algorithm>
#include "securec.h"
#include "acl/acl_rt.h"
#include "common/om2/dynamic_codegen/info_collect/const_value_collector.h"
#include "common/om2/dynamic_codegen/info_collect/kernel_code_builder.h"
#include "common/om2/dynamic_codegen/info_collect/special_kernel_rules.h"
#include "exe_graph/lowering/exe_graph_attrs.h"
#include "exe_graph/runtime/continuous_vector.h"
#include "exe_graph/runtime/gert_tensor_data.h"
#include "exe_graph/runtime/runtime_tensor.h"
#include "ge/ge_ir_build.h"
#include "graph/fast_graph/gert_graph_attributes.h"
#include "graph/debug/ge_attr_define.h"
#include "graph/utils/attr_utils.h"
#include "graph/utils/tensor_utils.h"
#include "kernel/known_subgraph/davinci_model_kernel.h"
#include "stage/stage_splitter.h"
#include "program_body_codegen_fixture.h"
#include "stub/gert_runtime_stub.h"
#include "common/om2/dynamic_codegen/plan_emitter.h"

namespace gert {
namespace om2 {
namespace {
using Type = Om2ValueType;
using Kind = ConstObjectKind;
using Bytes = std::vector<uint8_t>;

template <typename T>
Bytes ObjectBytes(const T &value) {
  const auto *begin = reinterpret_cast<const uint8_t *>(&value);
  return {begin, begin + sizeof(value)};
}

template <typename T>
Bytes VectorBytes(const std::vector<T> &items) {
  const size_t capacity = items.size() + 1U;
  auto storage = ContinuousVector::Create<T>(capacity);
  auto *vector = reinterpret_cast<TypedContinuousVector<T> *>(storage.get());
  EXPECT_EQ(vector->SetSize(items.size()), ge::GRAPH_SUCCESS);
  std::copy(items.begin(), items.end(), vector->MutableData());
  return {storage.get(), storage.get() + sizeof(ContinuousVector) + capacity * sizeof(T)};
}

template <typename T>
Bytes Replace(Bytes bytes, const size_t offset, const T &value) {
  if (offset > bytes.size()) {
    ADD_FAILURE() << "Payload offset exceeds buffer size";
    return bytes;
  }
  EXPECT_EQ(memcpy_s(bytes.data() + offset, bytes.size() - offset, &value, sizeof(value)), EOK);
  return bytes;
}

class ConstantConsumer final : public KernelCodeBuilder {
 public:
  ge::graphStatus Collect(const KernelCollectContext &context, KernelProgramInfo &info) override {
    int64_t type = 0;
    if (!ge::AttrUtils::GetInt(context.node.GetOpDescBarePtr(), "test_value_type", type)) {
      return ge::GRAPH_PARAM_INVALID;
    }
    info.execution_node_name = context.node.GetNamePtr();
    info.inputs = {{context.input_chain_indices.at(0U), static_cast<Type>(type)}};
    return ge::GRAPH_SUCCESS;
  }
};
REGISTER_KERNEL_CODE_BUILDER("Om2ConstantCoverageConsumer", ConstantConsumer);

class ConstantGraph {
 public:
  void Prepare(const Type type, const Bytes &bytes, const char *name = "value", const char *custom_symbol = nullptr) {
    auto producer = std::make_shared<ge::OpDesc>(name, "Const");
    ASSERT_EQ(producer->AddOutputDesc(ge::GeTensorDesc()), ge::GRAPH_SUCCESS);
    ASSERT_TRUE(
        ge::AttrUtils::SetZeroCopyBytes(producer, kConstValue, ge::Buffer::CopyFrom(bytes.data(), bytes.size())));
    constant = graph.AddNode(producer);
    auto consumer = std::make_shared<ge::OpDesc>("consumer", "Om2ConstantCoverageConsumer");
    ASSERT_EQ(consumer->AddInputDesc(ge::GeTensorDesc()), ge::GRAPH_SUCCESS);
    ASSERT_TRUE(ge::AttrUtils::SetInt(consumer, "test_value_type", static_cast<int64_t>(type)));
    if (custom_symbol != nullptr) {
      ASSERT_TRUE(ge::AttrUtils::SetStr(consumer, attr::kCustomRunFuncSymbol, custom_symbol));
    }
    auto *node = graph.AddNode(consumer);
    ASSERT_NE(constant, nullptr);
    ASSERT_NE(node, nullptr);
    ASSERT_NE(graph.AddEdge(constant, 0, node, 0), nullptr);
    ge::StagePlan plan;
    ASSERT_EQ(ge::StageAnalyzer(graph).Analyze(plan), ge::GRAPH_SUCCESS);
    ASSERT_EQ(ge::StageSplitter(graph).Split(plan, {}), ge::GRAPH_SUCCESS);
    ASSERT_EQ(graph.TopologicalSorting(), ge::GRAPH_SUCCESS);
    ASSERT_EQ(normalizer.Normalize(graph, info.chains), ge::GRAPH_SUCCESS);
    std::vector<uint32_t> inputs, outputs;
    ASSERT_EQ(normalizer.GetInputChainIndices(*node, inputs), ge::GRAPH_SUCCESS);
    const std::vector<Chain> input_chains;
    const std::vector<uint32_t> restored_indices;
    KernelCollectContext context(*node, inputs, outputs, input_chains, restored_indices);
    auto builder = KernelCodeBuilderFactory::GetInstance().Create("Om2ConstantCoverageConsumer");
    ASSERT_NE(builder, nullptr);
    info.main.kernels.resize(1U);
    ASSERT_EQ(builder->Collect(context, info.main.kernels[0]), ge::GRAPH_SUCCESS);
    info.main.kernels[0].code_builder = builder;
  }
  void SetObjectKind(Kind kind) {
    info.main.kernels[0].const_object_inputs = {kind};
  }
  ge::graphStatus Collect() {
    return ConstValueCollector().Collect(graph, normalizer, info);
  }
  uint32_t Index() const {
    return info.main.kernels.at(0).inputs.at(0).chain_index;
  }
  ge::ExecuteGraph graph{"constants"};
  ge::FastNode *constant = nullptr;
  ChainNormalizer normalizer;
  ProgramInfo info;
};

void ExpectInvalid(Kind kind, Type type, const Bytes &bytes, const char *name = "value") {
  ConstantGraph fixture;
  ASSERT_NO_FATAL_FAILURE(fixture.Prepare(type, bytes, name));
  fixture.SetObjectKind(kind);
  EXPECT_NE(fixture.Collect(), ge::GRAPH_SUCCESS);
  EXPECT_TRUE(fixture.info.custom_const_chains.empty());
}

Bytes PackedBytes(const ConstantGraph &fixture) {
  EXPECT_TRUE(fixture.info.custom_const_chains.empty());
  const auto &entries = fixture.info.exec_const_entries;
  if (entries.size() != 1U) {
    ADD_FAILURE() << "Expected one packed chain, got " << entries.size();
    return {};
  }
  EXPECT_EQ(entries[0].chain_index, fixture.Index());
  const auto start = fixture.info.exec_const_blob.cbegin() + entries[0].blob_offset;
  return {start, start + entries[0].size};
}

TEST(Om2ConstValueCoverage, PacksRawBytesWithoutRequiringAConsumerType) {
  const auto scalar = ObjectBytes(uint64_t{0x12345678U});
  for (auto type : {Type::kUnknown, Type::kInt64T, Type::kVoidPtr}) {
    ConstantGraph fixture;
    ASSERT_NO_FATAL_FAILURE(fixture.Prepare(type, scalar, "scalar"));
    ASSERT_EQ(fixture.Collect(), ge::GRAPH_SUCCESS);
    EXPECT_EQ(PackedBytes(fixture), scalar);
    ASSERT_EQ(fixture.info.exec_const_entries.size(), 1U);
    EXPECT_TRUE(fixture.info.exec_const_entries[0].is_inline);
  }
  const Bytes text{'x', 0U, 'y', 0U};
  ConstantGraph fixture;
  ASSERT_NO_FATAL_FAILURE(fixture.Prepare(Type::kUnknown, text, "text", "fxrt_CustomStringConsumer_Run"));
  ASSERT_TRUE(ge::AttrUtils::SetBool(fixture.constant->GetOpDescBarePtr(), "is_string", true));
  ASSERT_EQ(fixture.Collect(), ge::GRAPH_SUCCESS);
  EXPECT_EQ(PackedBytes(fixture), text);
  ASSERT_EQ(fixture.info.exec_const_entries.size(), 1U);
  EXPECT_TRUE(fixture.info.exec_const_entries[0].is_string);
  EXPECT_FALSE(fixture.info.exec_const_entries[0].is_inline);
}

TEST(Om2ConstValueCoverage, PlainStructuredConstantsKeepTheirInlineStorage) {
  const kernel::FileConstantNameAndMem file{"weights.bin", nullptr, 0U};
  for (const auto &item : std::vector<std::pair<Type, Bytes>>{
           {Type::kTypedContinuousVectorInt64Ptr, VectorBytes<int64_t>({7, -4})},
           {Type::kAclrtLaunchKernelCfgPtr, ObjectBytes(aclrtLaunchKernelCfg{})},
           {Type::kContinuousVectorFileConstantNameAndMemPtr, VectorBytes<kernel::FileConstantNameAndMem>({file})},
           {Type::kBytePtr, Bytes(128U, 0xABU)}}) {
    ConstantGraph fixture;
    ASSERT_NO_FATAL_FAILURE(fixture.Prepare(item.first, item.second));
    ASSERT_EQ(fixture.Collect(), ge::GRAPH_SUCCESS);
    EXPECT_EQ(PackedBytes(fixture), item.second);
  }
}

TEST(Om2ConstValueCoverage, CustomConsumerUsesModelBufferDataContract) {
  ge::ModelBufferData missing{};
  missing.length = 3U;
  const ge::ModelBufferData *null_handle = nullptr;
  for (const auto *symbol : {"ReadBuffer", "fxrt_FxDeserializeConstStorageShape_Run"}) {
    for (const auto &bytes : {Bytes{0U}, ObjectBytes(null_handle), ObjectBytes(&missing)}) {
      ConstantGraph fixture;
      ASSERT_NO_FATAL_FAILURE(fixture.Prepare(Type::kBytePtr, bytes, "buffer", symbol));
      EXPECT_NE(fixture.Collect(), ge::GRAPH_SUCCESS);
    }
    ge::ModelBufferData empty{};
    const auto *empty_handle = &empty;
    ConstantGraph empty_fixture;
    ASSERT_NO_FATAL_FAILURE(empty_fixture.Prepare(Type::kBytePtr, ObjectBytes(empty_handle), "buffer", symbol));
    ASSERT_EQ(empty_fixture.Collect(), ge::GRAPH_SUCCESS);
    ASSERT_EQ(empty_fixture.info.custom_const_chains.size(), 1U);
    EXPECT_EQ(empty_fixture.info.custom_const_chains[0].initializer, "model_buffer_data");
    EXPECT_TRUE(empty_fixture.info.custom_const_chains[0].payload.empty());
    EXPECT_TRUE(empty_fixture.info.exec_const_entries.empty());

    ge::ModelBufferData populated{};
    auto bytes = std::make_shared<std::array<uint8_t, 3U>>(std::array<uint8_t, 3U>{1U, 2U, 3U});
    populated.data = std::shared_ptr<uint8_t>(bytes, bytes->data());
    populated.length = 3U;
    const auto *populated_handle = &populated;
    ConstantGraph populated_fixture;
    ASSERT_NO_FATAL_FAILURE(populated_fixture.Prepare(Type::kBytePtr, ObjectBytes(populated_handle), "buffer", symbol));
    ASSERT_EQ(populated_fixture.Collect(), ge::GRAPH_SUCCESS);
    ASSERT_EQ(populated_fixture.info.custom_const_chains.size(), 1U);
    EXPECT_EQ(populated_fixture.info.custom_const_chains[0].initializer, "model_buffer_data");
    EXPECT_EQ(populated_fixture.info.custom_const_chains[0].payload, (Bytes{1U, 2U, 3U}));
    EXPECT_TRUE(populated_fixture.info.exec_const_entries.empty());
  }
}

CustomConstRestoreDescriptor CollectCustom(Kind kind, Type type, const Bytes &bytes, const char *name) {
  ConstantGraph fixture;
  fixture.Prepare(type, bytes, name);
  fixture.SetObjectKind(kind);
  EXPECT_EQ(fixture.Collect(), ge::GRAPH_SUCCESS);
  EXPECT_EQ(fixture.info.custom_const_chains.size(), 1U);
  if (fixture.info.custom_const_chains.empty()) {
    return {kInvalidProgramIndex, "", "", true, {0U}};
  }
  const auto &descriptor = fixture.info.custom_const_chains[0];
  EXPECT_EQ(descriptor.chain_index, fixture.Index());
  EXPECT_EQ(descriptor.producer_name, name);
  return descriptor;
}

template <typename T>
T ReadPayload(const Bytes &bytes, const size_t offset) {
  T value{};
  if (offset > bytes.size() || sizeof(value) > bytes.size() - offset) {
    ADD_FAILURE() << "Payload is too short";
    return value;
  }
  EXPECT_EQ(memcpy_s(&value, sizeof(value), bytes.data() + offset, sizeof(value)), EOK);
  return value;
}

TEST(Om2ConstValueCoverage, StorageShapeIgnoresUnusedDimensionsInTheBlobAndHash) {
  const StorageShape shape{{2, 3}, {6}};
  const auto clean = ObjectBytes(shape);
  const auto dirty = Replace(clean, sizeof(size_t) + 2U * sizeof(int64_t), int64_t{42});
  ConstantGraph first;
  ConstantGraph second;
  ASSERT_NO_FATAL_FAILURE(first.Prepare(Type::kGertStorageShapePtr, clean));
  ASSERT_NO_FATAL_FAILURE(second.Prepare(Type::kGertStorageShapePtr, dirty));
  first.SetObjectKind(Kind::kStorageShape);
  second.SetObjectKind(Kind::kStorageShape);
  ASSERT_EQ(first.Collect(), ge::GRAPH_SUCCESS);
  ASSERT_EQ(second.Collect(), ge::GRAPH_SUCCESS);
  EXPECT_EQ(PackedBytes(first), PackedBytes(second));
  EXPECT_EQ(first.info.exec_const_hash, second.info.exec_const_hash);
  const auto payload = PackedBytes(first);
  EXPECT_EQ(ReadPayload<size_t>(payload, 0U), 2U);
  EXPECT_EQ(ReadPayload<int64_t>(payload, sizeof(size_t)), 2);
  EXPECT_EQ(ReadPayload<int64_t>(payload, sizeof(Shape) + sizeof(size_t)), 6);
  ExpectInvalid(Kind::kStorageShape, Type::kGertStorageShapePtr, Replace(clean, 0U, size_t{Shape::kMaxDimNum + 1U}));
}

TEST(Om2ConstValueCoverage, TensorDataRestorationKeepsBorrowedAddressAndNormalizesEmptyPlacement) {
  int64_t data[] = {31, -41};
  const TensorData source(data, nullptr, sizeof(data), kOnHost);
  const auto value = CollectCustom(Kind::kTensorData, Type::kGertTensorDataObjectPtr, ObjectBytes(source), "data");
  EXPECT_EQ(value.initializer, "gert_tensor_data_object");
  EXPECT_TRUE(value.payload_is_string);
  EXPECT_EQ(std::string(value.payload.begin(), value.payload.end() - 1),
            std::to_string(reinterpret_cast<uintptr_t>(data)) + ",16," + std::to_string(kOnHost));
  EXPECT_EQ(value.payload.back(), 0U);
  for (const auto placement : {kOnHost, kTensorPlacementEnd}) {
    const TensorData empty(nullptr, nullptr, 0U, placement);
    const auto restored =
        CollectCustom(Kind::kTensorData, Type::kGertTensorDataObjectPtr, ObjectBytes(empty), "empty_data");
    EXPECT_EQ(std::string(restored.payload.begin(), restored.payload.end() - 1),
              "0,0," + std::to_string(kTensorPlacementEnd));
  }
  const size_t placement_offset = 2U * sizeof(void *) + sizeof(size_t);
  ExpectInvalid(Kind::kTensorData, Type::kGertTensorDataObjectPtr,
                Replace(ObjectBytes(source), placement_offset, kTensorPlacementEnd));
  ExpectInvalid(Kind::kTensorData, Type::kGertTensorDataObjectPtr,
                Replace(ObjectBytes(source), placement_offset, int32_t{-1}));
}

TEST(Om2ConstValueCoverage, GertTensorDataRestorationKeepsStreamAndRejectsInvalidPlacement) {
  int64_t data = 17;
  const TensorData source(&data, nullptr, sizeof(data), kOnHost);
  auto bytes = ObjectBytes(source);
  bytes.resize(sizeof(GertTensorData), 0U);
  bytes = Replace(bytes, sizeof(TensorData) + sizeof(uintptr_t), int64_t{13});
  for (const auto *name : {"const_gtd_probe", "const_shape_gtd_host_probe"}) {
    const auto value = CollectCustom(Kind::kTensorData, Type::kGertTensorDataPtr, bytes, name);
    EXPECT_EQ(value.initializer, "gert_tensor_data");
    EXPECT_TRUE(value.payload_is_string);
    EXPECT_EQ(std::string(value.payload.begin(), value.payload.end() - 1),
              std::to_string(reinterpret_cast<uintptr_t>(&data)) + ",8," + std::to_string(kOnHost) + ",13");
  }
  const auto invalid = Replace(bytes, 2U * sizeof(void *) + sizeof(size_t), kTensorPlacementEnd);
  ExpectInvalid(Kind::kTensorData, Type::kGertTensorDataPtr, invalid, "const_gtd_probe");
}

struct TensorSnapshot {
  uint64_t address;
  uint64_t size;
  int32_t placement;
  int32_t data_type;
  int32_t origin_format;
  int32_t storage_format;
  uint64_t expand_dims_size;
  uint64_t expand_dims_mask;
  uint32_t origin_dim_num;
  uint32_t storage_dim_num;
  int64_t origin_dims[Shape::kMaxDimNum];
  int64_t storage_dims[Shape::kMaxDimNum];
  uint64_t weight_index;
  uint64_t has_weight_index;
  uint64_t weight_data_offset;
  uint64_t weight_data_size;
};

std::string EmitTensorLeaves(const std::vector<CustomConstRestoreDescriptor> &constants) {
  codegen_detail::DynamicProgramModel model{};
  model.custom_const_chains = constants;
  codegen_detail::PlanArrays arrays;
  RuntimeSourceRequirements requirements;
  EXPECT_FALSE(codegen_detail::EmitCustomConstChainRef(model, arrays, requirements).empty());
  return (arrays.MovedSource() + arrays.LocalSource());
}

TEST(Om2ConstValueCoverage, TensorLeavesUseValidRankPrefixesAndInternCompleteValues) {
  for (const auto rank : std::array<size_t, 2U>{{0U, Shape::kMaxDimNum}}) {
    Tensor tensor({{}, {}}, {ge::FORMAT_ND, ge::FORMAT_ND, {}}, kOnHost, ge::DT_INT32, nullptr);
    tensor.SetSize(0U);
    std::string dims;
    for (size_t i = 0U; i < rank; ++i) {
      const auto dim = i == 0U ? 0 : -static_cast<int64_t>(i);
      tensor.MutableOriginShape().AppendDim(dim);
      tensor.MutableStorageShape().AppendDim(dim);
      dims += (i == 0U ? "" : ", ") + std::to_string(dim);
    }
    const auto first = CollectCustom(Kind::kTensor, Type::kGertTensorPtr, ObjectBytes(tensor), "first");
    auto second = first;
    second.chain_index = first.chain_index + 1U;
    const auto source = EmitTensorLeaves({first, second});
    const auto declaration = source.find("const TensorConstDef ");
    ASSERT_NE(declaration, std::string::npos);
    EXPECT_EQ(source.find("const TensorConstDef ", declaration + 1U), std::string::npos);
    EXPECT_NE(source.find("{" + dims + "}, {" + dims + "}"), std::string::npos);
    tensor.SetDataType(ge::DT_FLOAT);
    second = CollectCustom(Kind::kTensor, Type::kGertTensorPtr, ObjectBytes(tensor), "different");
    second.chain_index = first.chain_index + 1U;
    const auto changed = EmitTensorLeaves({first, second});
    const auto one = changed.find("const TensorConstDef ");
    ASSERT_NE(one, std::string::npos);
    EXPECT_NE(changed.find("const TensorConstDef ", one + 1U), std::string::npos);
  }
}

ge::graphStatus CheckIndependentTensorConstants(KernelContext *context) {
  auto *events = context->GetInputValue<uint64_t *>(0U);
  auto *first = context->GetInputValue<Tensor *>(1U);
  auto *second = context->GetInputValue<Tensor *>(2U);
  if (events == nullptr || first == nullptr || second == nullptr || first == second ||
      first->GetStorageShape().GetDimNum() != 1U || second->GetStorageShape().GetDimNum() != 1U ||
      first->GetStorageShape().GetDim(0U) != (events[0U] == 0U ? 3 : 99) || second->GetStorageShape().GetDim(0U) != 3) {
    return ge::GRAPH_FAILED;
  }
  first->MutableStorageShape().SetDim(0U, 99);
  ++events[0U];
  return ge::GRAPH_SUCCESS;
}
REGISTER_KERNEL(Om2IndependentTensorConstantsProbe).RunFunc(CheckIndependentTensorConstants);

class TensorConstSoUT : public ge::om2_test::DynamicPackageTest {};
TEST_F(TensorConstSoUT, SharedDefinitionRestoresTwoIndependentWritableTensors) {
  // slow_test_limit = 5000
  // Compiles and loads one generated SO to verify independent Tensor restoration.
  ge::GetThreadLocalContext().SetGraphOption(
      {{"ge.buildConfig", "make -s CXXFLAGS='-std=c++17 -fPIC -O0 -D_GLIBCXX_USE_CXX11_ABI=0'"}});
  GertRuntimeStub runtime;
  Tensor tensor({{3}, {3}}, {ge::FORMAT_ND, ge::FORMAT_ND, {}}, kOnHost, ge::DT_INT32, nullptr);
  tensor.SetSize(0U);
  auto constant = CollectCustom(Kind::kTensor, Type::kGertTensorPtr, ObjectBytes(tensor), "tensor");
  auto program = program_body_fixture::RegistryBindingProgram(false);
  for (const uint32_t chain : {2U, 3U}) {
    program.chains.push_back({chain, ChainSourceKind::kConstant});
    constant.chain_index = chain;
    program.custom_const_chains.push_back(constant);
  }
  program_body_fixture::UseRegisteredKernel(program.main.kernels[0U], "Om2IndependentTensorConstantsProbe",
                                            {{0U}, {2U}, {3U}});
  ProgramBodyCodegenOption option;
  option.model_name = "tensor_leaf_probe";
  option.source_file_name = "tensor_leaf_probe.cpp";
  option.makefile_file_name = "Makefile";
  ProgramBodyCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, option, generated), ge::SUCCESS);
  GertModelDataFile so;
  ASSERT_EQ(
      ge::Om2Utils::CompileGeneratedCppToSo(generated.artifacts, {option.model_name, option.model_name, 0U}, so, false),
      ge::SUCCESS);
  uint64_t events[1U]{};
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  GertModelDynamicLoadConfig dynamic;
  dynamic.rt_session = events;
  GertModelLoadConfig load;
  load.dynamic_config = &dynamic;
  ASSERT_EQ(runner.Load(load), ACL_SUCCESS);
  for (size_t i = 0U; i < 2U; ++i) {
    ASSERT_EQ(runner.Run({}), ACL_SUCCESS);
  }
  EXPECT_EQ(events[0U], 2U);
  EXPECT_EQ(runner.Unload(), ACL_SUCCESS);
}

TEST(Om2ConstValueCoverage, TensorRestorationNormalizesShapeOnlyTensorAcrossPolymorphicConsumers) {
  Tensor tensor({{3, 2}, {6}}, {ge::FORMAT_ND, ge::FORMAT_NCHW, {}}, kOnHost, ge::DT_INT32, nullptr);
  tensor.SetSize(0U);
  for (const auto &port :
       {std::make_pair(Type::kGertTensorPtr, Kind::kTensor), std::make_pair(Type::kGertShapePtr, Kind::kShape),
        std::make_pair(Type::kGertStorageShapePtr, Kind::kStorageShape)}) {
    const auto value = CollectCustom(port.second, port.first, ObjectBytes(tensor), "tensor");
    EXPECT_EQ(value.initializer, "gert_tensor");
    EXPECT_FALSE(value.payload_is_string);
    ASSERT_EQ(value.payload.size(), sizeof(TensorSnapshot));
    const auto snapshot = ReadPayload<TensorSnapshot>(value.payload, 0U);
    EXPECT_EQ(snapshot.address, 0U);
    EXPECT_EQ(snapshot.size, 0U);
    EXPECT_EQ(snapshot.placement, kTensorPlacementEnd);
    EXPECT_EQ(snapshot.data_type, ge::DT_INT32);
    EXPECT_EQ(snapshot.origin_format, ge::FORMAT_ND);
    EXPECT_EQ(snapshot.storage_format, ge::FORMAT_NCHW);
    EXPECT_EQ(snapshot.origin_dim_num, 2U);
    EXPECT_EQ(snapshot.storage_dim_num, 1U);
    EXPECT_EQ(snapshot.origin_dims[0], 3);
    EXPECT_EQ(snapshot.origin_dims[1], 2);
    EXPECT_EQ(snapshot.storage_dims[0], 6);
    EXPECT_EQ(snapshot.has_weight_index, 0U);
  }
  ExpectInvalid(Kind::kTensor, Type::kGertTensorPtr, Replace(ObjectBytes(tensor), 0U, size_t{Shape::kMaxDimNum + 1U}));
}

TEST(Om2ConstValueCoverage, TensorWeightMetadataAndMalformedObjectHeadersAreHandled) {
  int32_t data[] = {2, 3};
  const Tensor tensor({{2}, {2}}, {ge::FORMAT_ND, ge::FORMAT_ND, {}}, kOnHost, ge::DT_INT32, data);
  ConstantGraph fixture;
  ASSERT_NO_FATAL_FAILURE(fixture.Prepare(Type::kUnknown, ObjectBytes(tensor)));
  auto desc = fixture.constant->GetOpDescBarePtr()->MutableOutputDesc(0U);
  ASSERT_NE(desc, nullptr);
  ASSERT_TRUE(ge::AttrUtils::SetInt(desc, "om2_weight_index", 3));
  ge::TensorUtils::SetDataOffset(*desc, 64);
  ASSERT_EQ(fixture.Collect(), ge::GRAPH_SUCCESS);
  ASSERT_EQ(fixture.info.custom_const_chains.size(), 1U);
  const auto snapshot = ReadPayload<TensorSnapshot>(fixture.info.custom_const_chains[0].payload, 0U);
  EXPECT_EQ(snapshot.address, reinterpret_cast<uintptr_t>(data));
  EXPECT_EQ(snapshot.size, sizeof(data));
  EXPECT_EQ(snapshot.placement, kOnHost);
  EXPECT_EQ(snapshot.has_weight_index, 1U);
  EXPECT_EQ(snapshot.weight_index, 3U);
  EXPECT_EQ(snapshot.weight_data_offset, 64U);
  EXPECT_EQ(snapshot.weight_data_size, sizeof(data));
  const auto version_offset = sizeof(StorageShape) + sizeof(StorageFormat);
  const auto data_offset = version_offset + sizeof(uint32_t) + sizeof(ge::DataType);
  ExpectInvalid(Kind::kTensor, Type::kGertTensorPtr, Replace(ObjectBytes(tensor), version_offset, uint8_t{1U}));
  ExpectInvalid(Kind::kTensor, Type::kGertTensorPtr,
                Replace(ObjectBytes(tensor), data_offset + sizeof(void *), uintptr_t{1U}));
  ExpectInvalid(Kind::kTensor, Type::kGertTensorPtr,
                Replace(ObjectBytes(tensor), data_offset + 2U * sizeof(void *) + sizeof(size_t), kTensorPlacementEnd));
}

TEST(Om2ConstValueCoverage, FixedTensorPortRestoresObjectWithGenericPortMetadata) {
  const Tensor tensor({{2}, {2}}, {ge::FORMAT_ND, ge::FORMAT_ND, {}}, ge::DT_INT32);
  ConstantGraph fixture;
  ASSERT_NO_FATAL_FAILURE(fixture.Prepare(Type::kBytePtr, ObjectBytes(tensor)));
  fixture.info.main.kernels[0].code_builder.reset();
  fixture.info.main.kernels[0].const_object_inputs = {FindBuiltinConstObjectKind("SplitConstTensor", 0U, 2U, 2U)};
  ASSERT_EQ(fixture.Collect(), ge::GRAPH_SUCCESS);
  ASSERT_EQ(fixture.info.custom_const_chains.size(), 1U);
  EXPECT_EQ(fixture.info.custom_const_chains[0].initializer, "gert_tensor");
  EXPECT_TRUE(fixture.info.exec_const_entries.empty());
}

TEST(Om2ConstValueCoverage, KnownProcessLocalPointersKeepTheirRestorerAndNullsArePacked) {
  for (auto type : {Type::kFePlatFormInfosPtr, Type::kGeOpDescPtr, Type::kKernelFuncPtr}) {
    const auto address = CollectCustom(Kind::kProcessPointer, type, ObjectBytes(uintptr_t{4660U}), "pointer");
    EXPECT_EQ(address.initializer, "process_local_pointer");
    EXPECT_EQ(address.payload, (Bytes{'4', '6', '6', '0', 0U}));
    ExpectInvalid(Kind::kProcessPointer, type, Bytes{1U});
    ConstantGraph fixture;
    const auto bytes = ObjectBytes(uintptr_t{0U});
    ASSERT_NO_FATAL_FAILURE(fixture.Prepare(type, bytes));
    fixture.SetObjectKind(Kind::kProcessPointer);
    ASSERT_EQ(fixture.Collect(), ge::GRAPH_SUCCESS);
    EXPECT_EQ(PackedBytes(fixture), bytes);
  }
}

TEST(Om2ConstValueCoverage, RejectsBuilderConstObjectPortWithoutExplicitKind) {
  const StorageShape shape{{2, 3}, {6}};
  ConstantGraph fixture;
  ASSERT_NO_FATAL_FAILURE(fixture.Prepare(Type::kGertStorageShapePtr, ObjectBytes(shape)));
  EXPECT_EQ(fixture.Collect(), ge::GRAPH_PARAM_INVALID);
  EXPECT_TRUE(fixture.info.exec_const_entries.empty());
  fixture.SetObjectKind(FindBuiltinConstObjectKind("CalcUnalignedTensorSizeFromStorage", 1U, 2U, 1U));
  ASSERT_EQ(fixture.Collect(), ge::GRAPH_SUCCESS);
  EXPECT_EQ(PackedBytes(fixture).size(), sizeof(StorageShape));
}

TEST(Om2ConstValueCoverage, PlainBytesHaveNoTypedContractAndInvalidChainsFail) {
  ConstantGraph fixture;
  const auto bytes = ObjectBytes(int64_t{19});
  ASSERT_NO_FATAL_FAILURE(fixture.Prepare(Type::kInt64T, bytes));
  fixture.info.init.kernels = fixture.info.main.kernels;
  fixture.info.init.kernels[0].inputs[0].value_type = Type::kUInt64T;
  ASSERT_EQ(fixture.Collect(), ge::GRAPH_SUCCESS);
  EXPECT_EQ(PackedBytes(fixture), bytes);
  fixture.info.main.kernels[0].inputs[0].chain_index = kInvalidProgramIndex;
  EXPECT_NE(fixture.Collect(), ge::GRAPH_SUCCESS);
}

TEST(Om2ConstValueCoverage, SpecialBindingsMatchExactPortsAndRetainLegacyMetadata) {
  const auto *feed = FindSpecialFeedBinding("CreateNotifies", 0U);
  ASSERT_NE(feed, nullptr);
  EXPECT_EQ(feed->kind, ChainBindingKind::kNotifies);
  EXPECT_EQ(feed->phase, ChainBindingPhase::kRun);
  EXPECT_EQ(FindSpecialFeedBinding("CreateNotifies", 1U), nullptr);
  EXPECT_EQ(FindSpecialFeedBinding("GetSpaceRegistry", 1U), nullptr);
  EXPECT_EQ(FindConstResourceBinding("TilingParse", 3U), ChainBindingKind::kSpaceRegistry);
  EXPECT_EQ(FindConstResourceBinding("TilingParse", 1U), ChainBindingKind::kNone);
  EXPECT_EQ(FindConstResourceBinding("DavinciModelCreate", 16U), ChainBindingKind::kCustomOpRegistry);
  EXPECT_EQ(FindConstResourceBinding("SinkNodeBinWithHandle", 0U), ChainBindingKind::kBinary);
  EXPECT_EQ(FindConstResourceBinding("Other", 0U), ChainBindingKind::kNone);
}

TEST(Om2ConstValueCoverage, TensorAndVoidConsumersReconcileRegardlessOfVisitOrder) {
  const Tensor tensor({{2}, {2}}, {ge::FORMAT_ND, ge::FORMAT_ND, {}}, ge::DT_INT32);
  for (const auto first : {Type::kVoidPtr, Type::kGertTensorPtr}) {
    ConstantGraph fixture;
    ASSERT_NO_FATAL_FAILURE(fixture.Prepare(first, ObjectBytes(tensor)));
    fixture.SetObjectKind(first == Type::kGertTensorPtr ? Kind::kTensor : Kind::kNone);
    fixture.info.init.kernels = fixture.info.main.kernels;
    const auto second = first == Type::kVoidPtr ? Type::kGertTensorPtr : Type::kVoidPtr;
    fixture.info.main.kernels[0].inputs[0].value_type = second;
    fixture.SetObjectKind(second == Type::kGertTensorPtr ? Kind::kTensor : Kind::kNone);
    ASSERT_EQ(fixture.Collect(), ge::GRAPH_SUCCESS);
    ASSERT_EQ(fixture.info.custom_const_chains.size(), 1U);
    EXPECT_EQ(fixture.info.custom_const_chains[0].initializer, "gert_tensor");
  }
}

TEST(Om2ConstValueCoverage, RestoresBuiltinAicpuHostFunctionFromConsumerMetadata) {
  ConstantGraph fixture;
  ASSERT_NO_FATAL_FAILURE(fixture.Prepare(Type::kVoidPtr, ObjectBytes(uintptr_t{0U})));
  const auto nodes = fixture.graph.GetAllNodes();
  const auto consumer = std::find_if(nodes.cbegin(), nodes.cend(),
                                     [](const ge::FastNode *node) { return node->GetName() == "consumer"; });
  ASSERT_NE(consumer, nodes.cend());
  auto *const op = (*consumer)->GetOpDescBarePtr();
  op->SetType("AicpuHostExecFunc");
  ASSERT_TRUE(ge::AttrUtils::SetStr(op, ge::ATTR_NAME_FRAMEWORK_ORIGINAL_TYPE, "Stub"));

  ASSERT_EQ(fixture.Collect(), ge::GRAPH_SUCCESS);
  ASSERT_EQ(fixture.info.custom_const_chains.size(), 1U);
  const auto &descriptor = fixture.info.custom_const_chains.front();
  EXPECT_EQ(descriptor.chain_index, fixture.Index());
  EXPECT_EQ(descriptor.initializer, "aicpu_host_proc_func");
  EXPECT_EQ(descriptor.payload, (Bytes{'S', 't', 'u', 'b', 0U}));
  EXPECT_TRUE(fixture.info.exec_const_entries.empty());
}

TEST(Om2ConstValueCoverage, CompileTimeAndLoadBoundConstantsDoNotEnterBlob) {
  ConstantGraph fixture;
  ASSERT_NO_FATAL_FAILURE(fixture.Prepare(Type::kUnknown, {13U}));
  ASSERT_EQ(fixture.Collect(), ge::GRAPH_SUCCESS);
  EXPECT_EQ(PackedBytes(fixture), (Bytes{13U}));
  fixture.info.main.kernels[0].compile_time_const_chain_indices = {fixture.Index()};
  ASSERT_EQ(fixture.Collect(), ge::GRAPH_SUCCESS);
  EXPECT_TRUE(fixture.info.exec_const_entries.empty());
  fixture.info.main.kernels[0].compile_time_const_chain_indices.clear();
  fixture.info.chains[fixture.Index()].binding_phase = ChainBindingPhase::kLoad;
  ASSERT_EQ(fixture.Collect(), ge::GRAPH_SUCCESS);
  EXPECT_TRUE(fixture.info.exec_const_entries.empty());
}

TEST(Om2ConstValueCoverage, IfSelectorsAreTypedConsumersAndMissingValueAttributesFail) {
  ConstantGraph fixture;
  ASSERT_NO_FATAL_FAILURE(fixture.Prepare(Type::kUInt32T, ObjectBytes(uint32_t{1U})));
  ProgramStep selector;
  selector.kind = ProgramStepKind::kIf;
  selector.if_info.selector_chain_index = fixture.Index();
  selector.if_info.selector_value_type = Type::kUInt32T;
  fixture.info.main.regions.resize(1U);
  fixture.info.main.regions[0].steps = {selector};
  fixture.info.main.kernels.clear();
  ASSERT_EQ(fixture.Collect(), ge::GRAPH_SUCCESS);
  ASSERT_EQ(fixture.info.exec_const_entries.size(), 1U);
  EXPECT_EQ(fixture.info.exec_const_blob.front(), 1U);
  ASSERT_EQ(fixture.constant->GetOpDescBarePtr()->DelAttr(kConstValue), ge::GRAPH_SUCCESS);
  EXPECT_NE(fixture.Collect(), ge::GRAPH_SUCCESS);
}

TEST(Om2ConstValueCoverage, TensorDataVectorPacksCanonicalEmptyVectorIntoModelArena) {
  ContinuousVector empty{};
  empty.Init(0U);
  const auto bytes = ObjectBytes(empty);
  ConstantGraph fixture;
  ASSERT_NO_FATAL_FAILURE(fixture.Prepare(Type::kVoidPtr, bytes, "unrelated_name"));
  fixture.SetObjectKind(Kind::kTensorDataVector);
  fixture.info.init.kernels = fixture.info.main.kernels;
  ASSERT_EQ(fixture.Collect(), ge::GRAPH_SUCCESS);
  EXPECT_EQ(PackedBytes(fixture), bytes);
  ASSERT_EQ(fixture.info.exec_const_entries.size(), 1U);
  const auto &entry = fixture.info.exec_const_entries.front();
  EXPECT_FALSE(entry.is_inline);
  EXPECT_FALSE(entry.is_string);
  EXPECT_EQ(entry.size, sizeof(ContinuousVector));
  EXPECT_LE(entry.arena_offset + entry.size, fixture.info.exec_const_arena_size);
}

TEST(Om2ConstValueCoverage, TensorDataVectorPreservesPointerRestorationIncludingNull) {
  const auto value = CollectCustom(Kind::kTensorDataVector, Type::kVoidPtr, ObjectBytes(uintptr_t{0x1234U}), "ptr");
  EXPECT_EQ(value.initializer, "process_local_pointer");
  EXPECT_EQ(value.payload, (Bytes{'4', '6', '6', '0', 0U}));
  ConstantGraph fixture;
  const auto bytes = ObjectBytes(uintptr_t{0U});
  ASSERT_NO_FATAL_FAILURE(fixture.Prepare(Type::kVoidPtr, bytes));
  fixture.SetObjectKind(Kind::kTensorDataVector);
  ASSERT_EQ(fixture.Collect(), ge::GRAPH_SUCCESS);
  EXPECT_EQ(PackedBytes(fixture), bytes);
  EXPECT_TRUE(fixture.info.exec_const_entries.front().is_inline);
}

TEST(Om2ConstValueCoverage, TensorDataVectorRejectsMalformedAndNonemptyVectors) {
  for (const size_t size : {0U, 1U, 7U, 9U, 63U, 65U, 72U}) {
    SCOPED_TRACE(size);
    ExpectInvalid(Kind::kTensorDataVector, Type::kVoidPtr, Bytes(size, 0U));
  }
  ContinuousVector nonempty{};
  nonempty.Init(1U);
  ExpectInvalid(Kind::kTensorDataVector, Type::kVoidPtr, ObjectBytes(nonempty));
  ASSERT_EQ(nonempty.SetSize(1U), ge::GRAPH_SUCCESS);
  ExpectInvalid(Kind::kTensorDataVector, Type::kVoidPtr, ObjectBytes(nonempty));
  ContinuousVector empty{};
  empty.Init(0U);
  auto bytes = ObjectBytes(empty);
  bytes.back() = 1U;
  ExpectInvalid(Kind::kTensorDataVector, Type::kVoidPtr, bytes);
  bytes = ObjectBytes(empty);
  bytes[2U * sizeof(size_t)] = 1U;
  ExpectInvalid(Kind::kTensorDataVector, Type::kVoidPtr, bytes);
  ExpectInvalid(Kind::kProcessPointer, Type::kVoidPtr, ObjectBytes(empty));
}

TEST(Om2ConstValueCoverage, TensorDataVectorValidationDependsOnConsumerKind) {
  ContinuousVector nonempty{};
  nonempty.Init(1U);
  ASSERT_EQ(nonempty.SetSize(1U), ge::GRAPH_SUCCESS);
  ContinuousVector empty{};
  empty.Init(0U);
  auto malformed = ObjectBytes(empty);
  malformed.back() = 1U;
  for (const auto &bytes : {ObjectBytes(nonempty), malformed}) {
    SCOPED_TRACE(::testing::PrintToString(bytes));
    ASSERT_EQ(bytes.size(), sizeof(ContinuousVector));
    ConstantGraph plain;
    ASSERT_NO_FATAL_FAILURE(plain.Prepare(Type::kVoidPtr, bytes));
    plain.SetObjectKind(Kind::kNone);
    ASSERT_EQ(plain.Collect(), ge::GRAPH_SUCCESS);
    EXPECT_EQ(PackedBytes(plain), bytes);
    ExpectInvalid(Kind::kTensorDataVector, Type::kVoidPtr, bytes);
  }
}

TEST(Om2ConstValueCoverage, TensorDataVectorRejectsConflictingConsumersAndRestoration) {
  ContinuousVector empty{};
  empty.Init(0U);
  const auto bytes = ObjectBytes(empty);
  for (const auto kind : {Kind::kNone, Kind::kProcessPointer, Kind::kTensorData, Kind::kStorageShape}) {
    ConstantGraph fixture;
    ASSERT_NO_FATAL_FAILURE(fixture.Prepare(Type::kVoidPtr, bytes));
    fixture.SetObjectKind(Kind::kTensorDataVector);
    fixture.info.init.kernels = fixture.info.main.kernels;
    fixture.SetObjectKind(kind);
    EXPECT_NE(fixture.Collect(), ge::GRAPH_SUCCESS);
  }
  ConstantGraph text;
  ASSERT_NO_FATAL_FAILURE(text.Prepare(Type::kVoidPtr, bytes));
  text.SetObjectKind(Kind::kTensorDataVector);
  ASSERT_TRUE(ge::AttrUtils::SetBool(text.constant->GetOpDescBarePtr(), "is_string", true));
  EXPECT_NE(text.Collect(), ge::GRAPH_SUCCESS);
  ConstantGraph custom;
  ASSERT_NO_FATAL_FAILURE(custom.Prepare(Type::kVoidPtr, bytes, "custom", "ReadBuffer"));
  custom.SetObjectKind(Kind::kTensorDataVector);
  EXPECT_NE(custom.Collect(), ge::GRAPH_SUCCESS);
  ConstantGraph builtin;
  ASSERT_NO_FATAL_FAILURE(builtin.Prepare(Type::kVoidPtr, bytes));
  builtin.SetObjectKind(Kind::kTensorDataVector);
  for (auto *node : builtin.graph.GetAllNodes()) {
    if (node->GetName() == "consumer") {
      node->GetOpDescBarePtr()->SetType("AicpuHostExecFunc");
      ASSERT_TRUE(ge::AttrUtils::SetStr(node->GetOpDescBarePtr(), ge::ATTR_NAME_FRAMEWORK_ORIGINAL_TYPE, "Stub"));
    }
  }
  EXPECT_NE(builtin.Collect(), ge::GRAPH_SUCCESS);
}
}  // namespace
}  // namespace om2
}  // namespace gert
