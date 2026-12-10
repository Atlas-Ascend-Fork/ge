/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "custom_op_bindings.h"
#include "exe_graph/runtime/resource_usage_context.h"
#include "graph/ascend_string.h"
#include "runtime_attrs_binding.h"
#include "runtime/native_bindings/runtime_type_wrappers.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace ge {
namespace python_custom_op_native {
namespace {
namespace runtime_native = ::ge::python_runtime_native;

// gert::ResourceUsageContext 的借用视图，仅在 declare_resource_usage 回调内有效。
// 输入/输出/属性由 bridge 按 canonical IR 组装为 schema-bound 实参，故 tensor 与 attrs 查询接口
// 一律为 _get_* 内部接口；对外公开面只有 report_attached_stream。
// 本类不持有任何资源所有权：context 由框架侧 KernelRunContextBuilder 的 holder 管理，
// 辅流 key 的去重与统计全部在 C++ 侧 ResourceUsageCollector 完成，Python 侧不做任何缓存或合并。
class BorrowedResourceUsageContext {
 public:
  explicit BorrowedResourceUsageContext(gert::ResourceUsageContext *ctx)
      : ctx_(ctx), active_(std::make_shared<bool>(true)) {}

  // 上报本节点运行期将请求的辅流 key 列表，框架按 key 做 union 去重统计。
  // 必须先让 C++ 收集器记录空 key 的错误，再抛出 ValueError，避免算子捕获异常后编译仍成功。
  void ReportAttachedStream(const std::vector<std::string> &keys) const {
    std::vector<ge::AscendString> ascend_keys;
    ascend_keys.reserve(keys.size());
    bool has_empty_key = false;
    for (const auto &key : keys) {
      ascend_keys.emplace_back(key.c_str());
      has_empty_key = has_empty_key || (key.c_str()[0] == '\0');
    }
    const auto status = Get()->ReportAttachedStream(ascend_keys);
    if (has_empty_key) {
      throw std::invalid_argument("attached stream key must not be empty");
    }
    if (status != GRAPH_SUCCESS) {
      throw std::runtime_error("Failed to report attached stream, key count=" + std::to_string(keys.size()));
    }
  }

  py::object GetRequiredInputTensor(size_t ir_index) const {
    return CastRequiredTensor(Get()->GetRequiredInputTensor(ir_index), "Failed to get required input tensor");
  }

  py::object GetOptionalInputTensor(size_t ir_index) const {
    const auto *tensor = Get()->GetOptionalInputTensor(ir_index);
    return (tensor == nullptr) ? py::none() : CastTensor(tensor);
  }

  size_t GetDynamicInputNum(size_t ir_index) const {
    const auto *instance_info = Get()->GetIrInputInstanceInfo(ir_index);
    if (instance_info == nullptr) {
      throw std::runtime_error("Failed to get dynamic input instance info");
    }
    return instance_info->GetInstanceNum();
  }

  py::object GetDynamicInputTensor(size_t ir_index, size_t relative_index) const {
    return CastRequiredTensor(Get()->GetDynamicInputTensor(ir_index, relative_index),
                              "Failed to get dynamic input tensor");
  }

  py::object GetRequiredOutputTensor(size_t ir_index) const {
    return CastRequiredTensor(Get()->GetRequiredOutputTensor(ir_index), "Failed to get required output tensor");
  }

  size_t GetDynamicOutputNum(size_t ir_index) const {
    const auto *instance_info = Get()->GetIrOutputInstanceInfo(ir_index);
    if (instance_info == nullptr) {
      throw std::runtime_error("Failed to get dynamic output instance info");
    }
    return instance_info->GetInstanceNum();
  }

  py::object GetDynamicOutputTensor(size_t ir_index, size_t relative_index) const {
    return CastRequiredTensor(Get()->GetDynamicOutputTensor(ir_index, relative_index),
                              "Failed to get dynamic output tensor");
  }

  py::object GetAttrs() const {
    const auto *attrs = Get()->GetAttrs();
    if (attrs == nullptr) {
      throw std::runtime_error("Failed to get runtime attrs");
    }
    return py::cast(BorrowedRuntimeAttrs(attrs, active_));
  }

  void Invalidate() {
    if (active_ != nullptr) {
      *active_ = false;
    }
    ctx_ = nullptr;
  }

 private:
  gert::ResourceUsageContext *Get() const {
    if ((active_ == nullptr) || (!(*active_)) || (ctx_ == nullptr)) {
      throw std::runtime_error("Borrowed native object has expired");
    }
    return ctx_;
  }

  py::object CastTensor(const gert::Tensor *tensor) const {
    return py::cast(runtime_native::NativeTensor::Borrow(const_cast<gert::Tensor *>(tensor), active_));
  }

  py::object CastRequiredTensor(const gert::Tensor *tensor, const char *message) const {
    if (tensor == nullptr) {
      throw std::runtime_error(message);
    }
    return CastTensor(tensor);
  }

  gert::ResourceUsageContext *ctx_{nullptr};
  std::shared_ptr<bool> active_;
};

BorrowedResourceUsageContext BorrowResourceUsageContext(const py::capsule &ctx_handle) {
  // capsule 名做类型标签，防止把其它 context 的 capsule 误传进来造成类型混淆
  if ((ctx_handle.get_pointer() == nullptr) || (ctx_handle.name() == nullptr) ||
      (std::string(ctx_handle.name()) != "gert::ResourceUsageContext")) {
    throw std::invalid_argument("ctx_handle is invalid");
  }
  return BorrowedResourceUsageContext(static_cast<gert::ResourceUsageContext *>(ctx_handle.get_pointer()));
}

}  // namespace

void BindResourceUsageContext(py::module_ &m) {
  py::class_<BorrowedResourceUsageContext>(m, "ResourceUsageContext", "Borrowed view of gert::ResourceUsageContext")
      .def("report_attached_stream", &BorrowedResourceUsageContext::ReportAttachedStream, py::arg("keys"))
      .def("_get_required_input_tensor", &BorrowedResourceUsageContext::GetRequiredInputTensor, py::arg("ir_index"))
      .def("_get_optional_input_tensor", &BorrowedResourceUsageContext::GetOptionalInputTensor, py::arg("ir_index"))
      .def("_get_dynamic_input_num", &BorrowedResourceUsageContext::GetDynamicInputNum, py::arg("ir_index"))
      .def("_get_dynamic_input_tensor", &BorrowedResourceUsageContext::GetDynamicInputTensor, py::arg("ir_index"),
           py::arg("relative_index"))
      .def("_get_required_output_tensor", &BorrowedResourceUsageContext::GetRequiredOutputTensor, py::arg("ir_index"))
      .def("_get_dynamic_output_num", &BorrowedResourceUsageContext::GetDynamicOutputNum, py::arg("ir_index"))
      .def("_get_dynamic_output_tensor", &BorrowedResourceUsageContext::GetDynamicOutputTensor, py::arg("ir_index"),
           py::arg("relative_index"))
      .def("_get_attrs", &BorrowedResourceUsageContext::GetAttrs)
      .def("_invalidate", &BorrowedResourceUsageContext::Invalidate);
  m.def("_borrow_resource_usage_context", &BorrowResourceUsageContext, py::arg("ctx_handle"));
}

}  // namespace python_custom_op_native
}  // namespace ge
