/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <stdint.h>
#include "plog.h"
#include "slog_stub.h"

#ifdef __cplusplus
#ifndef LOG_CPP
extern "C" {
#endif
#endif  // __cplusplus

void dav_log(int module_id, const char *fmt, ...) {}

void DlogRecord(int moduleId, int level, const char *fmt, ...) {
  va_list valist;
  va_start(valist, fmt);
  if (moduleId & RUN_LOG_MASK) {
    ge::SlogStub::GetInstance()->Log(moduleId & (~RUN_LOG_MASK), DLOG_INFO, fmt, valist);
  } else {
    ge::SlogStub::GetInstance()->Log(moduleId, level, fmt, valist);
  }
  va_end(valist);
}

void DlogErrorInner(int module_id, const char *fmt, ...) {
  va_list valist;
  va_start(valist, fmt);
  ge::SlogStub::GetInstance()->Log(module_id, DLOG_ERROR, fmt, valist);
  va_end(valist);
}

void DlogWarnInner(int module_id, const char *fmt, ...) {
  va_list valist;
  va_start(valist, fmt);
  ge::SlogStub::GetInstance()->Log(module_id, DLOG_WARN, fmt, valist);
  va_end(valist);
}

void DlogInfoInner(int module_id, const char *fmt, ...) {
  va_list valist;
  va_start(valist, fmt);
  if (module_id & RUN_LOG_MASK) {
    ge::SlogStub::GetInstance()->Log(module_id & (~RUN_LOG_MASK), DLOG_INFO, fmt, valist);
  } else {
    ge::SlogStub::GetInstance()->Log(module_id, DLOG_INFO, fmt, valist);
  }
  va_end(valist);
}

void DlogDebugInner(int module_id, const char *fmt, ...) {
  va_list valist;
  va_start(valist, fmt);
  ge::SlogStub::GetInstance()->Log(module_id, DLOG_DEBUG, fmt, valist);
  va_end(valist);
}

void DlogEventInner(int module_id, const char *fmt, ...) {
  va_list valist;
  va_start(valist, fmt);
  ge::SlogStub::GetInstance()->Log((module_id & (~RUN_LOG_MASK)), DLOG_INFO, fmt, valist);
  va_end(valist);
}

void DlogInner(int module_id, int level, const char *fmt, ...) {
  dav_log(module_id, fmt);
}

int dlog_getlevel(int module_id, int *enable_event) {
  auto *stub = ge::SlogStub::GetInstance();
  if (enable_event != nullptr) {
    *enable_event = stub->GetEventLevel();
  }
  return stub->GetLevel();
}

int dlog_setlevel(int module_id, int level, int enable_event) {
  auto log_level = getenv("ASCEND_GLOBAL_LOG_LEVEL");
  // 设置环境变量时忽略用例代码里的设置
  if (log_level == nullptr) {
    ge::SlogStub::GetInstance()->SetLevel(level);
    ge::SlogStub::GetInstance()->SetEventLevel(enable_event);
  }
  return 0;
}

int CheckLogLevel(int moduleId, int log_level_check) {
  if (moduleId & RUN_LOG_MASK) {
    return 1;
  }
  if (moduleId == GE) {
    return log_level_check >= ge::SlogStub::GetInstance()->GetGeLevel();
  }
  return log_level_check >= dlog_getlevel(moduleId, nullptr);
}

// atc_static 以 LOG_CPP 编译（见 api/atc/CMakeLists.txt），其对 CheckLogLevel(int, int) 的引用为
// C++ 修饰符号 _Z13CheckLogLevelii；发布态该符号由 libascendalog.so 提供，而 DT 打桩态 slog 目标
// 映射为本桩（仅导出 C 链接符号），导致 libpyatc_wrapper.so 残留该强未定义符号，pyge 测试经
// ctypes RTLD_NOW 加载时报 undefined symbol。此处按发布态 libascendalog.so 的导出补充修饰名
// 别名，转发到上面的 C 链接实现（两者语义一致，均转发 SlogStub）。
extern "C" int _Z13CheckLogLevelii(int moduleId, int logLevel) __attribute__((alias("CheckLogLevel")));

int32_t AlogCheckDebugLevel(uint32_t moduleId, int32_t level) {
  return CheckLogLevel(static_cast<int>(moduleId), level);
}

int32_t AlogRecord(uint32_t moduleId, uint32_t logType, int32_t level, const char *fmt, ...) {
  (void)logType;
  va_list valist;
  va_start(valist, fmt);
  if (moduleId & RUN_LOG_MASK) {
    ge::SlogStub::GetInstance()->Log(static_cast<int>(moduleId & (~RUN_LOG_MASK)), DLOG_INFO, fmt, valist);
  } else {
    ge::SlogStub::GetInstance()->Log(static_cast<int>(moduleId), level, fmt, valist);
  }
  va_end(valist);
  return 0;
}

/**
 * @ingroup plog
 * @brief DlogReportInitialize: init log in service process before all device setting.
 * @return: 0: SUCCEED, others: FAILED
 */
int DlogReportInitialize() {
  return 0;
}

/**
 * @ingroup plog
 * @brief DlogReportFinalize: release log resource in service process after all device reset.
 * @return: 0: SUCCEED, others: FAILED
 */
int DlogReportFinalize() {
  return 0;
}

int DlogSetAttr(LogAttr logAttr) {
  return 0;
}

void DlogReportStop(int devId) {}

int DlogReportStart(int devId, int mode) {
  return 0;
}

void DlogFlush() {}

void DlogVaList(int module_id, int level, const char *fmt, va_list valist) {
  auto log_level = dlog_getlevel(module_id, nullptr);
  if ((log_level > level) || (level < ge::SlogStub::GetInstance()->GetConsoleLevel())) {
    return;
  }
  const int FMT_BUFF_SIZE = 1024;
  char fmt_buff[FMT_BUFF_SIZE] = {0};
  vsnprintf(fmt_buff, FMT_BUFF_SIZE, fmt, valist);
  switch (level) {
    case DLOG_DEBUG:
      printf("[DEBUG]%s\n", fmt_buff);
      break;
    case DLOG_INFO:
      printf("[INFO]%s\n", fmt_buff);
      break;
    case DLOG_WARN:
      printf("[WARN]%s\n", fmt_buff);
      break;
    case DLOG_ERROR:
      printf("[ERROR]%s\n", fmt_buff);
      break;
    default:
      printf("[UNKNOWN]%s\n", fmt_buff);
      break;
  }
}

#ifdef __cplusplus
#ifndef LOG_CPP
}
#endif  // LOG_CPP
#endif  // __cplusplus
