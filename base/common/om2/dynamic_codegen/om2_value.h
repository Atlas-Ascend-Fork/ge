/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef AIR_CXX_BASE_COMMON_OM2_DYNAMIC_CODEGEN_OM2_VALUE_H_
#define AIR_CXX_BASE_COMMON_OM2_DYNAMIC_CODEGEN_OM2_VALUE_H_

#include <cstdint>

namespace gert {
namespace om2 {
enum class Om2ValueType : uint8_t {
  kInt32T,
  kInt64T,
  kUInt32T,
  kUInt64T,
  kSizeT,
  kGeDataType,
  kGertTensorPlacement,
  kGertCoreTypeIndexPtr,
  kGeOppImplVersion,
  kRtTaskCfgInfoTPtr,
  kGertDfxExeArgPtr,
  kGertBuildTensorAttrPtr,
  kRtKernelLaunchArgsExComputeNodeDescPtr,
  kGertArgsInfosDescPtr,
  kGertContinuousVectorVectorInt32Ptr,
  kCStringPtr,
  kVoidPtr,
  kGertTensorPtr,
  kGertTensorDataPtr,
  kGertTensorDataObjectPtr,
  kGertShapePtr,
  kGertStorageShapePtr,
  kGertAllocatorPtr,
  kGeAllocatorPtr,
  kGertAllocatorsPtr,
  kRtStreamTPtr,
  kTypedContinuousVectorRtStreamTPtr,
  kRtNotifyTPtr,
  kTypedContinuousVectorRtNotifyTPtr,
  kTypedContinuousVectorInt64Ptr,
  kTypedContinuousVectorSizeTPtr,
  kGertAllocatorVectorPtr,
  kGertTensorDataVectorPtr,
  kTypedContinuousVectorArgsIndexToIoIndexPtr,
  kGertModelDescPtr,
  kOuterWeightMemPtr,
  kGertOpImplSpaceRegistryV2Ptr,
  kGertCustomOpRegistryPtr,
  kGertKernelBinDataPtr,
  kKernelFuncPtr,
  kGertRtKernelLaunchArgsExPtr,
  kFePlatFormInfosPtr,
  kGertTilingFwkDataPtr,
  kGertCacheableTilingFwkDataPtr,
  kGeOpDescPtr,
  kAicpuArgsHandlerPtr,
  kGertAicpuExtInfoHandlerPtr,
  kGertCoreNumInfosPtr,
  kGertOpExecuteOptionsPtr,
  kGertMixCoreArgsPtr,
  kAicpuHostProcFuncPtr,
  kGeDavinciModelPtr,
  kGertOpImplSpaceRegistryV2ArrayPtr,
  kMemoryBaseTypeOffsetPtr,
  kContinuousVectorFileConstantNameAndMemPtr,
  kUnknown,
  kBool,
  kBytePtr,
  kRtSessionPtr,
  kGeKernelBinPtr,
  kAclrtLaunchKernelAttrPtr,
  kAclrtLaunchKernelCfgPtr,
  kAclnnDeterministicConfigPtr,
  kAclnnOriginalDeterministicConfigPtr
};

}  // namespace om2
}  // namespace gert

#endif  // AIR_CXX_BASE_COMMON_OM2_DYNAMIC_CODEGEN_OM2_VALUE_H_
