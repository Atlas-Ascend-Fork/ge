/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef GE_FRAMEWORK_COMMON_CAST_PRECISION_H_
#define GE_FRAMEWORK_COMMON_CAST_PRECISION_H_

#include "graph/types.h"

namespace ge {
// A round trip is safe only if the intermediate type can represent the source values.
inline bool IsLossyCast(DataType src, DataType dst) {
  if (src == dst) {
    return false;
  }
  if (dst == DT_BOOL) {
    return true;
  }
  if ((src == DT_FLOAT16) || (src == DT_BF16) || (src == DT_FLOAT) || (src == DT_DOUBLE)) {
    switch (dst) {
      case DT_INT4:
      case DT_INT8:
      case DT_UINT8:
      case DT_INT16:
      case DT_UINT16:
      case DT_INT32:
      case DT_UINT32:
      case DT_INT64:
      case DT_UINT64:
      case DT_QINT8:
      case DT_QUINT8:
      case DT_QINT16:
      case DT_QUINT16:
      case DT_QINT32:
        return true;
      default:
        return false;
    }
  }
  return false;
}
}  // namespace ge

#endif  // GE_FRAMEWORK_COMMON_CAST_PRECISION_H_
