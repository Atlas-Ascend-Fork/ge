/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "program_optimizer.h"

#include <utility>

#include "common/checker.h"
#include "sync_stream_elide_pass.h"
#include "cacheable_func_handle_pass.h"
#include "memory_fast_path_pass.h"
#include "fuse_codegen_group_pass.h"

namespace gert {
namespace om2 {
ProgramOptimizer::ProgramOptimizer(ProgramOptimizeOption option) : option_(option) {
  if (option_.thread_num <= 1U) {
    AddPass(std::make_unique<SyncStreamElidePass>());
    AddPass(std::make_unique<MemoryFastPathPass>());
  }
  AddPass(std::make_unique<CacheableFuncHandlePass>());
  if (option_.thread_num <= 1U) {
    AddPass(std::make_unique<FuseCodegenGroupPass>());
  }
}

void ProgramOptimizer::AddPass(std::unique_ptr<ProgramPass> pass) {
  passes_.push_back(std::move(pass));
}

ge::Status ProgramOptimizer::Run(ProgramInfo &program_info) const {
  for (const auto &pass : passes_) {
    GE_ASSERT_NOTNULL(pass);
    bool changed = false;
    const auto ret = pass->Run(program_info, option_, changed);
    if (ret != ge::SUCCESS) {
      GELOGE(ret, "[OM2][Pass][%s] Failed", pass->Name());
      return ret;
    }
    if (changed) {
      GELOGI("[OM2][Pass][%s] Changed program", pass->Name());
    } else {
      GELOGD("[OM2][Pass][%s] Program unchanged", pass->Name());
    }
  }
  return ge::SUCCESS;
}
}  // namespace om2
}  // namespace gert
