/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "binary/binary_manager.h"

#include <cmath>
#include <fstream>
#include <iostream>
#include <fcntl.h>
#include "graph/anchor.h"
#include "graph/utils/type_utils.h"
#include "graph/debug/ge_attr_define.h"
#include "python_adapter/python_api_call.h"
#include "inc/te_fusion_check.h"
#include "common/tbe_op_info_cache.h"
#include "common/fusion_common.h"
#include "common/common_utils.h"
#include "common/te_context_utils.h"
#include "assemble_json/te_json_utils.h"
#include "cache/te_cache_manager.h"

namespace te {
namespace fusion {
using namespace ge;
using namespace nlohmann;
namespace {
const std::string RANGE_LIMITED = "limited";
}

void BinaryManager::GetHighPerformanceResFromJson(const nlohmann::json &jsonValue, bool &isHighPerformaceRes) {
  if (jsonValue.find("implMode") == jsonValue.end()) {
    isHighPerformaceRes = true;
  } else {
    std::string implMode = jsonValue.at("implMode").get<string>();
    if (implMode.empty() || implMode != "high_performance") {
      isHighPerformaceRes = false;
    }
  }
}

void BinaryManager::GetHighPerformanceResFromJsonList(const nlohmann::json &kernelList, bool &isHighPerformaceRes) {
  for (auto it = kernelList.begin(); it != kernelList.end(); ++it) {
    json singleKernel = *it;
    GetHighPerformanceResFromJson(singleKernel, isHighPerformaceRes);
    if (!isHighPerformaceRes) {
      break;
    }
  }
}

void BinaryManager::SetOpResAccordingCompileInfo(const OpBuildTaskPtr &opTask,
                                                 const nlohmann::json &kernelsCompileInfo) {
  OpBuildTaskResultPtr opResPtr = opTask->opRes;
  if (opResPtr == nullptr) {
    opResPtr = std::make_shared<OpBuildTaskResult>();
    TE_FUSION_CHECK((opResPtr == nullptr), {
      TE_WARNLOG("opResPtr is null, taskID[%lu:%lu].", opTask->graphId, opTask->taskId);
      return;
    })
  }

  std::string strKernelCompileInfo;
  if (kernelsCompileInfo.is_string()) {
    strKernelCompileInfo = kernelsCompileInfo.get<std::string>();
    TE_DBGLOG("Got string str_kernel_compile_info: %s.", strKernelCompileInfo.c_str());
  } else {
    strKernelCompileInfo = kernelsCompileInfo.dump();
    TE_DBGLOG("Dump json str_kernel_compile_info: %s", strKernelCompileInfo.c_str());
  }

  opResPtr->compile_info_str = strKernelCompileInfo;
  std::string compileInfoKey;
  bool bres = PythonApiCall::Instance().GenerateStrSha256HashValue(opResPtr->compile_info_str, compileInfoKey);
  TE_FUSION_CHECK(!bres, { TE_WARNLOG("Failed to generate the compile_info_key."); });
  opResPtr->compile_info_key = compileInfoKey;
  opTask->opRes = opResPtr;
}

void BinaryManager::SetMaxKernelIdAndIsHighPerformanceRes(const nlohmann::json &jsonValue,
                                                          const OpBuildTaskPtr &opTask) {
  if (jsonValue.find("maxKernelId") != jsonValue.end()) {
    TE_DBGLOG("start to set maxKernelId");
    uint64_t maxKernelId = jsonValue.at("maxKernelId").get<uint64_t>();
    opTask->maxKernelId = maxKernelId;
  } else {
    TE_DBGLOG("maxKernelId does not exist or is empty");
  }
  bool high_performance_res = true;
  if (jsonValue.find("kernelList") != jsonValue.end()) {
    json kernelList = jsonValue.at("kernelList");
    GetHighPerformanceResFromJsonList(kernelList, high_performance_res);
  }
  opTask->isHighPerformaceRes = high_performance_res;
}

void BinaryManager::ChangeShapeRangeExpressFromUnlimitedToMinMAx(std::vector<std::pair<int64_t, int64_t>> &shapeRange) {
  for (size_t i = 0; i < shapeRange.size(); i++) {
    if ((shapeRange[i].first == RANGE_UNLIMITED_LOW_ONE || shapeRange[i].first == RANGE_UNLIMITED_LOW_ZERO) &&
        shapeRange[i].second == RANGE_UNLIMITED_UP) {
      shapeRange[i].first = INT64_MIN;
      shapeRange[i].second = INT64_MAX;
    }
  }
}

}  // namespace fusion
}  // namespace te
