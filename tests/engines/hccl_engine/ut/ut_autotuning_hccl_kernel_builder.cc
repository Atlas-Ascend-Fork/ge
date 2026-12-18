/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "gtest/gtest.h"
#include <mockcpp/mockcpp.hpp>
#include <stdio.h>
#include <map>

#define private public
#define protected public
#include "hcom_all_reduce_fusion.h"
#include "hcom_plugin_manager.h"
#include "hcom_graph_optimizer.h"
#include "auto_tuning_plugin.h"
#include "auto_tuning_hcom_ops_kernel_info_store.h"
#include "auto_tuning_hcom_ops_kernel_builder.h"
#include "hcom_ops_kernel_info_store.h"
#include "ops_kernel_info_store_base.h"
#include "hcom_ops_stores.h"
#include "auto_tuning_hcom_all_reduce_fusion.h"
#include "tuning_utils.h"
#include "hcom_op_utils.h"
#undef private
#undef protected
#include "hccl_stub.h"
#include <stdlib.h>
#include <pthread.h>
#include "rt_external.h"
#include <iostream>
#include <fstream>
#include "llt_hccl_stub_ge.h"

using namespace std;
using namespace hccl;

static nlohmann::json allreduce_topo_switch_connect = {{"topology type", "switch connection"},
                                                       {"topology desc",
                                                        {{{"node type", "TOR"},
                                                          {"node name", "tor0"},
                                                          {"link info",
                                                           {{{"link id", "0"},
                                                             {"local port name", "port0"},
                                                             {"local ip address", "100.100.83.1"},
                                                             {"opposite type", "SERVER"},
                                                             {"opposite name", "server0"},
                                                             {"opposite port name", "eth8"},
                                                             {"opposite ip address", "100.100.83.178"}}}}}}}};

class AutoTuningHcclKernelBuilderTest : public testing::Test {
 protected:
  static void SetUpTestCase() {
    nlohmann::json rank_table = {
        {"status", "completed"},
        {"deploy_mode", "lab"},
        {"device_num", "4"},
        {"server_num", "2"},
        {"boardType", "0"},
        {"para_plane_location", "device"},
        {"para_plane_nic_num", "2"},
        {"para_plane_nic_name", {"eth0", "eth1"}},
        {"instance_count", "4"},
        {"device_count", "4"},
        {"instance_list",
         {{{"pod_name", ""},
           {"rank_id", "0"},
           {"server_id", "10.0.0.10"},
           {"devices", {{{"device_id", "1"}, {"device_ip", "192.168.0.12"}, {"ref_ip", "192.168.10.13"}}}}},
          {{"pod_name", ""},
           {"rank_id", "1"},
           {"server_id", "10.0.0.10"},
           {"devices", {{{"device_id", "0"}, {"device_ip", "192.168.1.12"}, {"ref_ip", "192.168.11.13"}}}}},
          {{"pod_name", ""},
           {"rank_id", "2"},
           {"server_id", "10.0.0.11"},
           {"devices", {{{"device_id", "0"}, {"device_ip", "192.168.0.14"}, {"ref_ip", "192.168.10.15"}}}}},
          {{"pod_name", ""},
           {"rank_id", "3"},
           {"server_id", "10.0.0.11"},
           {"devices", {{{"device_id", "1"}, {"device_ip", "192.168.1.14"}, {"ref_ip", "192.168.11.15"}}}}}}},
        {"server_list",
         {
             {{"server_id", "192.168.10.2"},
              {"para_plane_info",
               {{{"eth1", "192.168.210.2"}, {"ref_ip", "192.168.210.1"}},
                {{"eth0", "192.168.200.2"}, {"ref_ip", "192.168.200.1"}}}}

             },
             {{"server_id", "192.168.10.3"},
              {"para_plane_info",
               {{{"eth0", "192.168.200.3"}, {"ref_ip", "192.168.200.1"}},
                {{"eth1", "192.168.210.3"}, {"ref_ip", "192.168.210.1"}}}}

             },

         }}};
    char file_name[] = "./ut_AutoTuningHcclKernelBuilderTest.json";

    std::ofstream outfile(file_name, std::ios::out | std::ios::trunc | std::ios::binary);

    if (outfile.is_open()) {
      HCCL_INFO("open %s success", file_name);
    } else {
      HCCL_INFO("open %s failed", file_name);
    }

    outfile << std::setw(4) << rank_table << std::endl;
    outfile.close();

    std::cout << "\033[36m--AutoTuningHcclKernelBuilderTest SetUP--\033[0m" << std::endl;
  }
  static void TearDownTestCase() {
    char file_name[] = "./ut_AutoTuningHcclKernelBuilderTest.json";
    remove(file_name);
    std::cout << "\033[36m--AutoTuningHcclKernelBuilderTest TearDown--\033[0m" << std::endl;
  }
  // Some expensive resource shared by all tests.
  virtual void SetUp() {
    std::cout << "A Test SetUP" << std::endl;
  }
  virtual void TearDown() {
    std::cout << "A Test TearDown" << std::endl;
  }
};

class NodeTest : public ge::Node {
 public:
  NodeTest() {
    ;
  };
  ~NodeTest() {
    ;
  };
};

TEST_F(AutoTuningHcclKernelBuilderTest, ut_CalcOpRunningParam) {
  AutoTuningHcomOpsKernelBuilder autoTuningHcomKernelBuilder;
  HcclResult ret;
  ret = hrtSetDevice(0);
  EXPECT_EQ(ret, HCCL_SUCCESS);
  ge::NodePtr nodeptr(new NodeTest);
  ge ::Status ge_ret = ge::INTERNAL_ERROR;

  // TensorUtilsEx 未被 stub，真实实现操作 stub 对象会 SEGV，此处 mock 隔离
  // （CalcOpRunningParam→HCCLOpsKernelBuilder::SetOpOutputMemSize→CalcHCCLOutputMemSize→TensorUtilsEx）
  MOCKER_CPP(&HCCLOpsKernelBuilder::SetOpOutputMemSize).stubs().will(returnValue(HCCL_SUCCESS));

  std::string type = HCCL_KERNEL_OP_TYPE_SEND;
  nodeptr->GetOpDesc()->SetType(type);
  ge_ret = autoTuningHcomKernelBuilder.CalcOpRunningParam(*nodeptr);
  EXPECT_EQ(ge_ret, ge::SUCCESS);

  type = HCCL_KERNEL_OP_TYPE_BROADCAST;
  nodeptr->GetOpDesc()->SetType(type);
  ge_ret = autoTuningHcomKernelBuilder.CalcOpRunningParam(*nodeptr);
  EXPECT_EQ(ge_ret, ge::SUCCESS);

  type = HCCL_KERNEL_OP_TYPE_ALLREDUCE;
  nodeptr->GetOpDesc()->SetType(type);
  ge_ret = autoTuningHcomKernelBuilder.CalcOpRunningParam(*nodeptr);
  EXPECT_EQ(ge_ret, ge::SUCCESS);

  type = HCCL_KERNEL_OP_TYPE_REDUCESCATTER;
  nodeptr->GetOpDesc()->SetType(type);
  ge_ret = autoTuningHcomKernelBuilder.CalcOpRunningParam(*nodeptr);
  EXPECT_EQ(ge_ret, ge::SUCCESS);

  type = HCCL_KERNEL_OP_TYPE_REDUCE;
  nodeptr->GetOpDesc()->SetType(type);
  ge_ret = autoTuningHcomKernelBuilder.CalcOpRunningParam(*nodeptr);
  EXPECT_EQ(ge_ret, ge::SUCCESS);

  type = HCCL_KERNEL_OP_TYPE_RECEIVE;
  nodeptr->GetOpDesc()->SetType(type);
  ge_ret = autoTuningHcomKernelBuilder.CalcOpRunningParam(*nodeptr);
  EXPECT_EQ(ge_ret, ge::SUCCESS);
}

TEST_F(AutoTuningHcclKernelBuilderTest, ut_generateTask) {
  ge::NodePtr nodeptr(new NodeTest);
  ge::Buffer tempBuffer;
  ge::RunContext runContext_dummy;
  AutoTuningHcomOpsKernelBuilder autoTuningHcomKernelBuilder;

  std::vector<domi::TaskDef> taskDefList;
  rtError_t rt_ret = RT_ERROR_NONE;
  rtStream_t stream;
  s64 streamId = 10000;
  nodeptr->GetOpDesc()->SetStreamId((s64)streamId);

  std::string type = HCCL_KERNEL_OP_TYPE_ALLREDUCE;
  nodeptr->GetOpDesc()->SetType(type);

  ge ::Status ge_ret = ge::INTERNAL_ERROR;
  ge_ret = autoTuningHcomKernelBuilder.GenerateTask(*nodeptr, runContext_dummy, taskDefList);
  EXPECT_EQ(ge_ret, ge::SUCCESS);
}

// 构造带有效 privateDef 与 1 条 kernelHcclInfo 的任务信息, privateDef 生命周期由调用方保证
static ge::GETaskInfo BuildAutoTuningTask(AUTO_TUNING_HCCL_KERNEL_INFO_PRIVATE_DEF &privateDef, void *stream) {
  ge::GETaskInfo task = {};
  task.privateDef = &privateDef;
  task.privateDefLen = sizeof(AUTO_TUNING_HCCL_KERNEL_INFO_PRIVATE_DEF);
  task.stream = stream;
  ge::GETaskKernelHcclInfo hcclInfo = {};
  hcclInfo.inputDataAddr = reinterpret_cast<void *>(0x10);
  hcclInfo.outputDataAddr = reinterpret_cast<void *>(0x20);
  hcclInfo.count = 1;
  task.kernelHcclInfo.push_back(hcclInfo);
  return task;
}

// mock桩：hrtMallocHost 分配真实堆内存, 供 InitAlltoAllHostMem 写入
static HcclResult UtMallocHostStub(void **hostPtr, u64 size) {
  *hostPtr = malloc(size);
  return (*hostPtr != nullptr) ? HCCL_SUCCESS : HCCL_E_INTERNAL;
}

// mock桩：hrtFreeHost 释放 UtMallocHostStub 分配的内存
static HcclResult UtFreeHostStub(void *hostPtr) {
  free(hostPtr);
  return HCCL_SUCCESS;
}

// mock桩：SalGetDataTypeSize 使 INT8 的 unitSize 确定, 便于断言 host 内存缓存的 key
static HcclResult UtDataTypeSizeStub(HcclDataType dataType, u32 &unitSize) {
  unitSize = (dataType == HCCL_DATA_TYPE_INT8) ? 1U : 4U;
  return HCCL_SUCCESS;
}

TEST_F(AutoTuningHcclKernelBuilderTest, ut_AutoTuningGetHcclInfo_When_KernelHcclInfoEmpty_Expect_ReturnHCCL_E_PARA) {
  AutoTuningHcomOpsKernelInfoStore infoStore;
  ge::GETaskInfo task = {};
  ge::GETaskKernelHcclInfo hcclInfo;
  HcclResult ret = infoStore.GetHcclInfo(task, hcclInfo);
  EXPECT_EQ(ret, HCCL_E_PARA);
}

TEST_F(AutoTuningHcclKernelBuilderTest,
       ut_AutoTuningGetHcclInfo_When_KernelHcclInfoSizeNotOne_Expect_ReturnHCCL_E_PARA) {
  AutoTuningHcomOpsKernelInfoStore infoStore;
  ge::GETaskInfo task = {};
  ge::GETaskKernelHcclInfo hcclInfo1 = {};
  ge::GETaskKernelHcclInfo hcclInfo2 = {};
  task.kernelHcclInfo.push_back(hcclInfo1);
  task.kernelHcclInfo.push_back(hcclInfo2);
  ge::GETaskKernelHcclInfo hcclInfoOut;
  HcclResult ret = infoStore.GetHcclInfo(task, hcclInfoOut);
  EXPECT_EQ(ret, HCCL_E_PARA);
}

TEST_F(AutoTuningHcclKernelBuilderTest, ut_AutoTuningGetHcclInfo_When_KernelHcclInfoSizeOne_Expect_ReturnHCCL_SUCCESS) {
  AutoTuningHcomOpsKernelInfoStore infoStore;
  ge::GETaskInfo task = {};
  ge::GETaskKernelHcclInfo hcclInfo = {};
  hcclInfo.count = 128;
  task.kernelHcclInfo.push_back(hcclInfo);
  ge::GETaskKernelHcclInfo hcclInfoOut = {};
  HcclResult ret = infoStore.GetHcclInfo(task, hcclInfoOut);
  EXPECT_EQ(ret, HCCL_SUCCESS);
  EXPECT_EQ(hcclInfoOut.count, 128);
}

TEST_F(AutoTuningHcclKernelBuilderTest,
       ut_AutoTuningHcomAllGatherOpKernel_When_KernelHcclInfoEmpty_Expect_ReturnHCCL_E_PARA) {
  AutoTuningHcomOpsKernelInfoStore infoStore;
  ge::GETaskInfo task = {};
  HcclResult ret = infoStore.HcomAllGatherOpKernel(task);
  EXPECT_EQ(ret, HCCL_E_PARA);
}

TEST_F(AutoTuningHcclKernelBuilderTest, ut_AutoTuningHcomAllGatherOpKernel_When_StreamNull_Expect_ReturnHCCL_E_PARA) {
  AutoTuningHcomOpsKernelInfoStore infoStore;
  AUTO_TUNING_HCCL_KERNEL_INFO_PRIVATE_DEF privateDef = {1, ORIGINAL_GRAPH_KNOWNSHAPE_TYPE, 8, HCCL_DATA_TYPE_INT8};
  ge::GETaskInfo task = BuildAutoTuningTask(privateDef, nullptr);
  HcclResult ret = infoStore.HcomAllGatherOpKernel(task);
  EXPECT_EQ(ret, HCCL_E_PARA);
}

TEST_F(AutoTuningHcclKernelBuilderTest,
       ut_AutoTuningHcomAllGatherOpKernel_When_UnknownShape_Expect_ReturnHCCL_E_NOT_SUPPORT) {
  AutoTuningHcomOpsKernelInfoStore infoStore;
  AUTO_TUNING_HCCL_KERNEL_INFO_PRIVATE_DEF privateDef = {1, ORIGINAL_GRAPH_UNKNOWNSHAPE_TYPE, 8, HCCL_DATA_TYPE_INT8};
  u64 dummyStream = 1;
  ge::GETaskInfo task = BuildAutoTuningTask(privateDef, &dummyStream);
  HcclResult ret = infoStore.HcomAllGatherOpKernel(task);
  EXPECT_EQ(ret, HCCL_E_NOT_SUPPORT);
}

TEST_F(AutoTuningHcclKernelBuilderTest,
       ut_AutoTuningHcomReduceOpKernel_When_KernelHcclInfoEmpty_Expect_ReturnHCCL_E_PARA) {
  AutoTuningHcomOpsKernelInfoStore infoStore;
  ge::GETaskInfo task = {};
  HcclResult ret = infoStore.HcomReduceOpKernel(task);
  EXPECT_EQ(ret, HCCL_E_PARA);
}

TEST_F(AutoTuningHcclKernelBuilderTest, ut_AutoTuningHcomReduceOpKernel_When_StreamNull_Expect_ReturnHCCL_E_PARA) {
  AutoTuningHcomOpsKernelInfoStore infoStore;
  AUTO_TUNING_HCCL_KERNEL_INFO_PRIVATE_DEF privateDef = {1, ORIGINAL_GRAPH_KNOWNSHAPE_TYPE, 8, HCCL_DATA_TYPE_INT8};
  ge::GETaskInfo task = BuildAutoTuningTask(privateDef, nullptr);
  HcclResult ret = infoStore.HcomReduceOpKernel(task);
  EXPECT_EQ(ret, HCCL_E_PARA);
}

TEST_F(AutoTuningHcclKernelBuilderTest,
       ut_AutoTuningHcomReduceOpKernel_When_UnknownShape_Expect_ReturnHCCL_E_NOT_SUPPORT) {
  AutoTuningHcomOpsKernelInfoStore infoStore;
  AUTO_TUNING_HCCL_KERNEL_INFO_PRIVATE_DEF privateDef = {1, ORIGINAL_GRAPH_UNKNOWNSHAPE_TYPE, 8, HCCL_DATA_TYPE_INT8};
  u64 dummyStream = 1;
  ge::GETaskInfo task = BuildAutoTuningTask(privateDef, &dummyStream);
  HcclResult ret = infoStore.HcomReduceOpKernel(task);
  EXPECT_EQ(ret, HCCL_E_NOT_SUPPORT);
}

TEST_F(AutoTuningHcclKernelBuilderTest,
       ut_AutoTuningHcomReduceScatterOpKernel_When_KernelHcclInfoEmpty_Expect_ReturnHCCL_E_PARA) {
  AutoTuningHcomOpsKernelInfoStore infoStore;
  ge::GETaskInfo task = {};
  HcclResult ret = infoStore.HcomReduceScatterOpKernel(task);
  EXPECT_EQ(ret, HCCL_E_PARA);
}

TEST_F(AutoTuningHcclKernelBuilderTest,
       ut_AutoTuningHcomReduceScatterOpKernel_When_StreamNull_Expect_ReturnHCCL_E_PARA) {
  AutoTuningHcomOpsKernelInfoStore infoStore;
  AUTO_TUNING_HCCL_KERNEL_INFO_PRIVATE_DEF privateDef = {1, ORIGINAL_GRAPH_KNOWNSHAPE_TYPE, 8, HCCL_DATA_TYPE_INT8};
  ge::GETaskInfo task = BuildAutoTuningTask(privateDef, nullptr);
  HcclResult ret = infoStore.HcomReduceScatterOpKernel(task);
  EXPECT_EQ(ret, HCCL_E_PARA);
}

TEST_F(AutoTuningHcclKernelBuilderTest,
       ut_AutoTuningHcomReduceScatterOpKernel_When_UnknownShape_Expect_ReturnHCCL_E_NOT_SUPPORT) {
  AutoTuningHcomOpsKernelInfoStore infoStore;
  AUTO_TUNING_HCCL_KERNEL_INFO_PRIVATE_DEF privateDef = {1, ORIGINAL_GRAPH_UNKNOWNSHAPE_TYPE, 8, HCCL_DATA_TYPE_INT8};
  u64 dummyStream = 1;
  ge::GETaskInfo task = BuildAutoTuningTask(privateDef, &dummyStream);
  HcclResult ret = infoStore.HcomReduceScatterOpKernel(task);
  EXPECT_EQ(ret, HCCL_E_NOT_SUPPORT);
}

TEST_F(AutoTuningHcclKernelBuilderTest,
       ut_AutoTuningHcomAlltoAllOpKernel_When_KnownShapeAndValidInput_Expect_ReturnHCCL_SUCCESS) {
  AutoTuningHcomOpsKernelInfoStore infoStore;
  // outputBytes 非零使 recvCount 非零, 已知 shape 走到 H2D 拷贝分支(hrtMemcpyAsync)
  AUTO_TUNING_HCCL_KERNEL_INFO_PRIVATE_DEF privateDef = {1, ORIGINAL_GRAPH_KNOWNSHAPE_TYPE, 16, HCCL_DATA_TYPE_INT8};
  u64 dummyStream = 1;
  ge::GETaskInfo task = BuildAutoTuningTask(privateDef, &dummyStream);

  MOCKER(hrtMallocHost).stubs().with(mockcpp::any()).will(invoke(UtMallocHostStub));
  MOCKER(hrtFreeHost).stubs().with(mockcpp::any()).will(invoke(UtFreeHostStub));
  MOCKER(SalGetDataTypeSize).stubs().with(mockcpp::any()).will(invoke(UtDataTypeSizeStub));
  MOCKER(hrtMemcpyAsync).stubs().with(mockcpp::any()).will(returnValue(HCCL_SUCCESS));

  HcclResult ret = infoStore.HcomAlltoAllOpKernel(task);
  EXPECT_EQ(ret, HCCL_SUCCESS);
  // host 内存已按 recvCount 键入缓存并按 INT8 初始化为 1
  EXPECT_EQ(infoStore.mapCountTypeHostMem_.size(), 1U);
  EXPECT_EQ(*(reinterpret_cast<s8 *>(infoStore.mapCountTypeHostMem_[16][HCCL_DATA_TYPE_INT8].get())), 1);
  GlobalMockObject::verify();
}

TEST_F(AutoTuningHcclKernelBuilderTest,
       ut_AutoTuningHcomAllReduceOpKernel_When_UnknownShape_Expect_ReturnHCCL_SUCCESS) {
  AutoTuningHcomOpsKernelInfoStore infoStore;
  // 动态 shape 走 ADDR_D2D 地址刷新拷贝分支(hrtMemcpyAsync)
  AUTO_TUNING_HCCL_KERNEL_INFO_PRIVATE_DEF privateDef = {1, ORIGINAL_GRAPH_UNKNOWNSHAPE_TYPE, 8, HCCL_DATA_TYPE_INT8};
  u64 dummyStream = 1;
  ge::GETaskInfo task = BuildAutoTuningTask(privateDef, &dummyStream);

  MOCKER(hrtMemcpyAsync).stubs().with(mockcpp::any()).will(returnValue(HCCL_SUCCESS));

  HcclResult ret = infoStore.HcomAllReduceOpKernel(task);
  EXPECT_EQ(ret, HCCL_SUCCESS);
  GlobalMockObject::verify();
}

TEST_F(AutoTuningHcclKernelBuilderTest, ut_AutoTuningGetRankSizeFromDesc_When_NoRankSizeAttr_Expect_ReturnHCCL_E_PARA) {
  AutoTuningHcomOpsKernelBuilder builder;
  ge::NodePtr nodeptr(new NodeTest);
  uint32_t rankSize = 0;
  ge::AttrUtils::HasAttr(nodeptr->GetOpDesc(), "DUMMY_SET_FALSE_RANK_SIZE");  // HasAttr("rank_size")返回false
  HcclResult ret = builder.GetRankSizeFromDesc(nodeptr->GetOpDesc(), rankSize, HCCL_KERNEL_OP_TYPE_ALLGATHER);
  EXPECT_EQ(ret, HCCL_E_PARA);
  EXPECT_EQ(rankSize, 0);
}

TEST_F(AutoTuningHcclKernelBuilderTest,
       ut_AutoTuningGetRankSizeFromDesc_When_GetRankSizeFailed_Expect_ReturnHCCL_E_PARA) {
  AutoTuningHcomOpsKernelBuilder builder;
  ge::NodePtr nodeptr(new NodeTest);
  uint32_t rankSize = 0;
  ge::AttrUtils::HasAttr(nodeptr->GetOpDesc(), "DUMMY_SET_TRUE_RANK_SIZE");
  ge::dummy_Int64MAP.erase("rank_size");  // 使 GetInt("rank_size")返回false
  HcclResult ret = builder.GetRankSizeFromDesc(nodeptr->GetOpDesc(), rankSize, HCCL_KERNEL_OP_TYPE_ALLGATHER);
  EXPECT_EQ(ret, HCCL_E_PARA);
}

TEST_F(AutoTuningHcclKernelBuilderTest,
       ut_AutoTuningGetRankSizeFromDesc_When_NotAllGatherOp_Expect_ReturnHCCL_SUCCESS) {
  AutoTuningHcomOpsKernelBuilder builder;
  ge::NodePtr nodeptr(new NodeTest);
  uint32_t rankSize = 0;
  HcclResult ret = builder.GetRankSizeFromDesc(nodeptr->GetOpDesc(), rankSize, HCCL_KERNEL_OP_TYPE_ALLREDUCE);
  EXPECT_EQ(ret, HCCL_SUCCESS);
  EXPECT_EQ(rankSize, 0);
}

TEST_F(AutoTuningHcclKernelBuilderTest, ut_AutoTuningGetRankSizeFromDesc_When_ValidRankSize_Expect_ReturnHCCL_SUCCESS) {
  AutoTuningHcomOpsKernelBuilder builder;
  ge::NodePtr nodeptr(new NodeTest);
  uint32_t rankSize = 0;
  ge::AttrUtils::HasAttr(nodeptr->GetOpDesc(), "DUMMY_SET_TRUE_RANK_SIZE");
  ge::AttrUtils::SetInt(nodeptr->GetOpDesc(), "rank_size", 8);
  HcclResult ret = builder.GetRankSizeFromDesc(nodeptr->GetOpDesc(), rankSize, HCCL_KERNEL_OP_TYPE_ALLGATHER);
  EXPECT_EQ(ret, HCCL_SUCCESS);
  EXPECT_EQ(rankSize, 8);
}

TEST_F(AutoTuningHcclKernelBuilderTest, ut_AutoTuningSetOpMemAttr_When_GetGroupFailed_Expect_ReturnHCCL_E_PARA) {
  AutoTuningHcomGraphOptimizer optimizer;
  ge::NodePtr nodeptr(new NodeTest);
  ge::AttrUtils::HasAttr(nodeptr->GetOpDesc(), "DUMMY_SET_TRUE_GROUP");
  ge::dummyStringMAP.erase("group");  // 使 GetStr("group")返回false
  HcclResult ret = optimizer.SetOpMemAttr(*nodeptr, HCCL_KERNEL_OP_TYPE_ALLREDUCE, 0);
  EXPECT_EQ(ret, HCCL_E_PARA);
}

TEST_F(AutoTuningHcclKernelBuilderTest, ut_AutoTuningSetOpMemAttr_When_GroupEmpty_Expect_ReturnHCCL_E_PARA) {
  AutoTuningHcomGraphOptimizer optimizer;
  ge::NodePtr nodeptr(new NodeTest);
  ge::AttrUtils::HasAttr(nodeptr->GetOpDesc(), "DUMMY_SET_TRUE_GROUP");
  ge::AttrUtils::SetStr(nodeptr->GetOpDesc(), "group", "");
  HcclResult ret = optimizer.SetOpMemAttr(*nodeptr, HCCL_KERNEL_OP_TYPE_ALLREDUCE, 0);
  EXPECT_EQ(ret, HCCL_E_PARA);
}

TEST_F(AutoTuningHcclKernelBuilderTest,
       ut_AutoTuningSetOpMemAttr_When_NotBroadcastWithValidGroup_Expect_ReturnHCCL_SUCCESS) {
  AutoTuningHcomGraphOptimizer optimizer;
  ge::NodePtr nodeptr(new NodeTest);
  ge::AttrUtils::HasAttr(nodeptr->GetOpDesc(), "DUMMY_SET_TRUE_GROUP");
  ge::AttrUtils::SetStr(nodeptr->GetOpDesc(), "group", HCCL_WORLD_GROUP);
  HcclResult ret = optimizer.SetOpMemAttr(*nodeptr, HCCL_KERNEL_OP_TYPE_ALLREDUCE, 1024);
  EXPECT_EQ(ret, HCCL_SUCCESS);
}

TEST_F(AutoTuningHcclKernelBuilderTest, ut_AutoTuningSetOpMemAttr_When_BroadcastOp_Expect_ReturnHCCL_SUCCESS) {
  AutoTuningHcomGraphOptimizer optimizer;
  ge::NodePtr nodeptr(new NodeTest);
  ge::AttrUtils::HasAttr(nodeptr->GetOpDesc(), "DUMMY_SET_TRUE_GROUP");
  ge::AttrUtils::SetStr(nodeptr->GetOpDesc(), "group", HCCL_WORLD_GROUP);
  HcclResult ret = optimizer.SetOpMemAttr(*nodeptr, HCCL_KERNEL_OP_TYPE_BROADCAST, 0);
  EXPECT_EQ(ret, HCCL_SUCCESS);
}
