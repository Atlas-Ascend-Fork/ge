/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef BASE_COMMON_OM2_DYNAMIC_CODEGEN_EXEC_EMITTER_H_
#define BASE_COMMON_OM2_DYNAMIC_CODEGEN_EXEC_EMITTER_H_

#include <sstream>
#include "common/om2/dynamic_codegen/program_codegen_model.h"
#include "common/om2/dynamic_codegen/runtime_source_emitter.h"

namespace gert {
namespace om2 {
namespace codegen_detail {
struct DirectMainRuns {
  std::ostringstream tables;
  std::vector<std::string> names;

  std::string EmitRoot() const {
    std::ostringstream out;
    out << "  static constexpr std::array<DirectRunDef, " << names.size() << "U> kMainDirectRuns{{";
    if (!names.empty()) {
      out << "\n";
    }
    for (size_t i = 0U; i < names.size(); ++i) {
      const auto &name = names[i];
      if (name.empty()) {
        out << "    {nullptr, {nullptr, 0U}},\n";
      } else {
        out << "    {" << name << "Ops, {" << name << ", sizeof(" << name << ") / sizeof(" << name << "[0])}},\n";
      }
    }
    out << (names.empty() ? "" : "  ") << "}};\n";
    return out.str();
  }
};

class SharedPlanData;

void BuildSharedExecPlan(DynamicProgramModel &model);
void MergeSharedExecBodies(DynamicProgramModel &serial, DynamicProgramModel &mt);
std::string EmitViewExecBindings(const DynamicProgramModel &model, const std::string &prefix, bool emit_bodies,
                                 SharedPlanData &shared);
bool EmitUnboundMtEntries(const DynamicProgramModel &model, std::string &output);

std::vector<FusedGroupInfo> AnalyzeFusableGroups(const DynamicProgramModel &model,
                                                 const std::vector<SerialFusedGroupPlan> &plans);

void CollectFusedMemberKernels(const std::vector<FusedGroupInfo> &groups, const DynamicProgramModel &model,
                               std::set<uint32_t> &members);

bool EmitMainProgramCalls(const DynamicProgramModel &program_model, DirectMainRuns &runs, std::string &output);

}  // namespace codegen_detail
}  // namespace om2
}  // namespace gert
#endif
