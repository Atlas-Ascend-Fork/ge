/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef AIR_CXX_BASE_COMMON_OM2_DYNAMIC_CODEGEN_INFO_COLLECT_EXEC_CONST_PACKER_H_
#define AIR_CXX_BASE_COMMON_OM2_DYNAMIC_CODEGEN_INFO_COLLECT_EXEC_CONST_PACKER_H_

#include <map>
#include <string>

#include "graph/error_codes.h"
#include "program_info.h"

namespace gert {
namespace om2 {
constexpr uint64_t kExecConstAlignment = 16U;
constexpr uint64_t kExecConstHashBasis = 14695981039346656037ULL;
constexpr uint64_t kExecConstHashPrime = 1099511628211ULL;

class ExecConstPacker {
 public:
  ge::graphStatus Add(uint32_t chain_index, const void *data, uint64_t size, bool is_string);
  ge::graphStatus Finalize(ProgramInfo &program) const;

 private:
  struct Value {
    std::string bytes;
    bool is_string;
  };
  std::map<uint32_t, Value> values_;
};
}  // namespace om2
}  // namespace gert

#endif  // AIR_CXX_BASE_COMMON_OM2_DYNAMIC_CODEGEN_INFO_COLLECT_EXEC_CONST_PACKER_H_
