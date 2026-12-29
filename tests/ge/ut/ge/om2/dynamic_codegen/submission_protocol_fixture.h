/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */
#ifndef GE_TESTS_OM2_SUBMISSION_PROTOCOL_FIXTURE_H_
#define GE_TESTS_OM2_SUBMISSION_PROTOCOL_FIXTURE_H_

const char *SubmissionProbeFunctions() {
  return R"(
namespace om2 {
struct MtProbeHost { uintptr_t events[10U]; uint32_t (*wait)(); };
struct SubmissionProbe {
  uint32_t (*wait)();
  const uint32_t *required;
  bool fail_free{false};
  uint32_t checks{0U};
};
uint32_t SubmissionFree(gert::KernelContext *raw) {
  return reinterpret_cast<SubmissionProbe *>(raw)->fail_free ? 17U : 0U;
}
uint32_t SubmissionLaunch(gert::KernelContext *) { return 0U; }
uint32_t SubmissionCheck(gert::KernelContext *raw) {
  auto &state = *reinterpret_cast<SubmissionProbe *>(raw);
  const uint32_t expected[] = {422U, 422U, 450U};
  if (state.checks >= 3U || *state.required != expected[state.checks++]) { return 18U; }
  return state.wait();
}
)";
}

const char *SubmissionProbeEntry() {
  return R"(int32_t CheckDualFixture(Om2DynamicProgramBody &serial) {
  multithread::MultiThreadSchedule schedule;
  schedule.worker_types = {1U, 2U, 0U};
  schedule.launch_worker_index = 1U;
  schedule.removed_launch_free_edges = 3U;
  schedule.worker_offsets = {0U, 6U, 7U, 7U};
  schedule.rows = {{multithread::ScheduleOp::kRunKernel, 0U, 422U, 1U}, {multithread::ScheduleOp::kRunKernel, 2U, 0U, 2U},
                   {multithread::ScheduleOp::kRunKernel, 0U, 200U, 3U}, {multithread::ScheduleOp::kRunKernel, 2U, 0U, 4U},
                   {multithread::ScheduleOp::kRunKernel, 0U, 450U, 5U}, {multithread::ScheduleOp::kRunKernel, 2U, 0U, 6U},
                   {multithread::ScheduleOp::kRunKernel, 1U, 0U, 450U}};
  SubmissionProbe state{serial.chains_[0U].GetValue<MtProbeHost *>()->wait, nullptr};
  RunEntry entries[] = {{&SubmissionFree, reinterpret_cast<gert::KernelContext *>(&state)},
                        {&SubmissionLaunch, reinterpret_cast<gert::KernelContext *>(&state)},
                        {&SubmissionCheck, reinterpret_cast<gert::KernelContext *>(&state)}};
  std::vector<gert::Chain> chains(kMtPlan.model->chains.count);
  const ExecView view{chains.data(), {nullptr, entries, nullptr}, {0U, 3U, 0U}, 0U, &kMtPlan, &schedule};
  Exec *raw = nullptr;
  if (kMtPlan.exec.create(serial.runtime_, view, raw) != 0) { return 1; }
  std::unique_ptr<Exec> body(raw);
  state.required = &body->required_launch_;
  if (kMtPlan.exec.start(*body) != 0) { return 2; }
  for (bool fail : {false, true, false}) {
    state.fail_free = fail;
    state.checks = 0U;
    const auto ret = kMtPlan.exec.main(*body, serial.run_stream_);
    if (fail && (ret != kFailed || state.checks != 0U || *state.required != 0U)) { return 3; }
    if (!fail && (ret != 0 || state.checks != 3U || *state.required != 450U)) { return 4; }
  }
  kMtPlan.exec.stop(*body);
  return 0;
}
}
)";
}

TEST_F(ProgramBodyCodegenUT, SuccessfulFreeKeepsMaximumSubmissionTargetAndFailedFreeActivatesNothing) {
  auto variants = MtRuntimeProbeVariants(3U);
  const std::string probe = std::string(SubmissionProbeFunctions()) + SubmissionProbeEntry();
  ASSERT_NO_FATAL_FAILURE(RunMtRuntimeProbe(variants, "submission_target_maximum", probe));
}
#endif
