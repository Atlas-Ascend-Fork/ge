/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef GE_TESTS_AUTOFUSE_SCOPED_AUTOFUSE_TEST_UTILS_H_
#define GE_TESTS_AUTOFUSE_SCOPED_AUTOFUSE_TEST_UTILS_H_

#include <cstdarg>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include "common/autofuse_platform_api.h"
#include "securec.h"
#include "tests/depends/slog/src/slog_stub.h"

namespace ge {
class RecordingSlog : public SlogStub {
 public:
  RecordingSlog() {
    SetLevelDebug();
  }

  void Log(int, int level, const char *format, va_list args) override {
    if ((level != DLOG_INFO) && (level != DLOG_WARN) && (level != DLOG_ERROR)) {
      return;
    }
    char buffer[2048] = {0};
    if (vsnprintf_s(buffer, sizeof(buffer), sizeof(buffer) - 1U, format, args) < 0) {
      return;
    }
    const std::lock_guard<std::mutex> lock(mutex_);
    logs_.emplace_back(buffer);
  }

  size_t CountContains(const std::string &keyword) const {
    const std::lock_guard<std::mutex> lock(mutex_);
    size_t count = 0U;
    for (const auto &log : logs_) {
      if (log.find(keyword) != std::string::npos) {
        ++count;
      }
    }
    return count;
  }

  void Clear() {
    const std::lock_guard<std::mutex> lock(mutex_);
    logs_.clear();
  }

 private:
  mutable std::mutex mutex_;
  std::vector<std::string> logs_;
};

class ScopedLogRecorder {
 public:
  ScopedLogRecorder() {
    Recorder()->Clear();
    SlogStub::SetInstance(Recorder());
  }

  ~ScopedLogRecorder() {
    SlogStub::SetInstance(nullptr);
  }

  static std::shared_ptr<RecordingSlog> Recorder() {
    static auto recorder = std::make_shared<RecordingSlog>();
    return recorder;
  }
};

class ScopedAutofusePlatformGuard {
 public:
  explicit ScopedAutofusePlatformGuard(const std::string &platform) {
    ResetAutofusePlatform();
    status_ = SetAutofusePlatform(platform);
  }

  ~ScopedAutofusePlatformGuard() {
    ResetAutofusePlatform();
  }

  graphStatus Status() const {
    return status_;
  }

 private:
  graphStatus status_ = GRAPH_FAILED;
};
}  // namespace ge
#endif  // GE_TESTS_AUTOFUSE_SCOPED_AUTOFUSE_TEST_UTILS_H_
