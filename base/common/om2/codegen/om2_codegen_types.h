/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef AIR_CXX_BASE_COMMON_OM2_CODEGEN_TYPES_H_
#define AIR_CXX_BASE_COMMON_OM2_CODEGEN_TYPES_H_

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "common/opskernel/ops_kernel_info_types.h"
#include "common/om2/codegen/ast/ast_nodes.h"
#include "ast/ast_context.h"
#include "framework/common/taskdown_common.h"
#include "graph/op_desc.h"
#include "proto/task.pb.h"
#include "common/math/ge_math_util.h"
#include "framework/om2/model_data/gert_model_data.h"
#include "task_args_manager/om2_codegen_arg_types.h"

namespace ge {
constexpr int64_t kInvalidOpIndex = -1;
constexpr int64_t kInvalidOpId = -1;
constexpr int32_t kInvalidAnchorIndex = -1;
constexpr uint64_t kSessionScopeMemoryMask = 0x100000000UL;
constexpr int32_t kWidthPerChar = 3;  // 转八进制字符串时每个字符的宽度

struct VarAddrInfo {
  uint64_t size{0U};
  size_t var_index{0U};
  std::string symbol_hint;
};

using VarAddrRangeMap = std::map<uint64_t, VarAddrInfo>;

struct VarAddressMatch {
  uint64_t root_logic_addr{0U};
  uint64_t inner_offset{0U};
  uint64_t root_size{0U};
  size_t var_index{0U};
  std::string symbol_hint;
};

// 不被算子直接引用的条目（如拷贝源变量）没有槽位下标，FillVarAddrTable 跳过它们，
// 但它们必须在固化表内，否则 CopyVarData 找不到源数据的地址与初始数据偏移。
constexpr uint32_t kVarNoSlot = 0xFFFFFFFFU;

// 转换动作种类。由 Codegen 在发射固化表时从算子类型字符串映射得到，
// 模型 SO 侧只对枚举 switch、不做任何字符串比较——SO 无法 include
// framework/common/framework_types_internal.h，手写字符串字面量一旦与常量脱钩就静默失配。
enum class VarTransKind : uint8_t {
  kNoOp = 0U,         // Reshape / ReFormat / SqueezeV2 / UnsqueezeV2：跳过该节点
  kFormat = 1U,       // TransData / TransposeD：格式转换
  kCast = 2U,         // Cast：数据类型转换
  kUnsupported = 3U,  // 其余：运行期报错（编译期已被 IsTransSupport 拦下，此处是防御）
};

// 转换链节点 dims 的定长上限。var_fixup_table_builder 按它把 src_dims/dst_dims 补齐到定长，
// var_mgr_file_code_generator 按它发射产物内 TransNode::src_dims[N] 并遍历读取——
// 两侧必须同值，否则生成器会越界读补齐后的数组，故只在此处定义一份。
constexpr size_t kVarDimsMax = 8U;

// 转换链节点的编译期固化形态。dims 定长 kVarDimsMax，与生成产物内 TransNode::src_dims[8] 一致。
struct VarTransNodeFixup {
  VarTransKind kind{VarTransKind::kUnsupported};
  uint32_t src_format{0U};
  uint32_t dst_format{0U};
  uint32_t src_data_type{0U};
  uint32_t dst_data_type{0U};
  std::vector<int64_t> src_dims;
  std::vector<int64_t> dst_dims;
  // 真实维数，src 与 dst 各一个。不能用 src_dims.size()：补齐后恒为 kVarDimsMax，
  // 转换单元拿它与 perm 长度比对会让 transpose 失败，GetItemNumByShape 连乘时补齐的 0
  // 会把乘积归零。src/dst 也须分开：格式转换会改变维数（NCHW 4 维 → NC1HWC0 5 维）。
  uint32_t src_dim_num{0U};
  uint32_t dst_dim_num{0U};
};

// 变量槽位元数据：Codegen 为每个变量算子分配的槽位下标与变量名。纯编译期产物、不落盘，
// 槽位下标经固化表直接编进模型 SO。
struct VarSlotMeta {
  uint32_t slot{0U};
  std::string var_name;
};

// 变量固化表条目：编译期算好全部字段，Codegen 直接发射为模型 SO 内的 C++ 常量。
struct VarFixupEntry {
  uint32_t slot{kVarNoSlot};
  std::string var_key;
  uint64_t size{0U};
  uint64_t memory_type{0U};
  uint32_t data_type{0U};  // 条目自身的数据类型，供阶段 C 判定拷贝是否需要 CAST
  uint64_t logic_addr{0U};
  uint64_t extern_dev_addr{0U};
  uint64_t init_data_offset{0U};
  uint64_t init_data_size{0U};
  // 转换链。非空 ⟺ 本模型将执行该转换：三条静态判据已在构表期一次求值，不满足者根本不写入
  // 本字段与 trans_src_var_key，故 codegen 与产物侧都无需再判图标识，运行期只保留容器
  // is_loaded 探测这一个动态判据。判据本身见 var_fixup_table_builder.cc 的 BuildFixupEntry。
  std::vector<VarTransNodeFixup> trans_road;
  // 转换源键。转换源不在本模型固化表内，SO 只能凭该键向容器只查询；
  // 键的公式所在头文件不在 SO 可见范围内，故必须编译期算好。与 trans_road 成对写入或成对留空。
  std::string trans_src_var_key;
  std::string copy_src_var_key;  // 空表示无变量间拷贝；非空时该键在本表内
  uint32_t copy_src_data_type{0U};
};

// 变量固化表与权重数据块。数据块内偏移按 entries 顺序累加各变量初始数据长度，
// 偏移分配与数据块写入必须在同一步骤内完成，否则固化值与落盘内容错位。
struct VarFixupTable {
  uint64_t graph_id{0U};
  std::vector<VarFixupEntry> entries;
  std::vector<uint8_t> weight_data;
};

// "模型有变量"的唯一判据：固化表非空。BuildVarFixupTable 只在 var_metas 为空时留下空表，
// 且每个 var_name 恰好入表一次、构建失败一律向上传播 ⇒ entries.empty() 与"模型无变量"严格
// 等价。var_mgr.cpp 生成门控、resources.cpp 变量准备段与入口声明发射门控全读这一个函数。
inline bool HasVariables(const VarFixupTable &table) {
  return !table.entries.empty();
}

struct OpInputEdges {
  std::vector<int64_t> input_op_ids;
  std::vector<int32_t> input_anchor_indices;
  std::vector<std::string> output_var_names;
};

struct RuntimeResourceSemantic {
  uint64_t total_mem_size{0U};
  uint64_t zero_copy_size{0U};
  uint64_t total_weight_size{0U};
  uint32_t stream_num{0U};
  uint32_t notify_num{0U};
  uint32_t event_num{0U};
  uint32_t label_num{0U};
  uint32_t kernel_bin_num{0U};
  uint64_t logic_mem_base{0U};
  uint64_t logic_weight_base{0U};
  uint64_t logic_var_base{0U};
  uint64_t var_size{0U};
  std::map<uint64_t, om2::MemInfo> memory_infos;
  bool has_label_switch{false};
  bool has_label_goto{false};
  bool has_hccl{false};
  std::map<uint32_t, uint32_t> hccl_follow_stream_counts;
  std::vector<std::string> stream_flag_values;
  std::vector<std::string> bind_flag_values;
  // TS 内存块的大小（已按 64 字节对齐），下标即 TS 内存块下标；为空表示模型不含 TS 张量
  std::vector<uint64_t> ts_block_sizes;
};

struct ModelIoEntry {
  uint32_t index{0U};
  int64_t memory_offset{0};
  uint32_t update_host_args_index{0U};
  bool is_input{true};
  bool is_addr_refreshable{true};
  int64_t addr_offset{0};
  int64_t memory_size{0};  // 拷贝模式下的 ModelIo 区大小（拷贝越界防护）
  uint32_t allocation_id{UINT32_MAX};
  uint32_t copy_allocation_id{UINT32_MAX};
  uint64_t copy_offset{0};
  bool use_active_copy_src{false};
};

enum HostInputKind : uint32_t {
  HOST_INPUT_SINGLE = 0U,      // 单独拷贝：H2D 到自己的槽位后刷新 args
  HOST_INPUT_MERGEABLE = 1U,   // 潜在合并候选：地址可刷新、size 在 (0, 上限] 内、非 host 标记输入
  HOST_INPUT_ADDR_FIXED = 2U,  // 地址编译期固定（拷贝模式）：槽位位于正常 FM 区，落位后免刷新 args
};

// host 输入可参与合并的烘焙 size 上限（ge.exec.input_fusion_size 的取值上限）
constexpr int64_t kHostInputMergeMaxBytes = 32LL * 1024LL * 1024LL;

struct HostInputEntry {
  int64_t memory_offset{0};
  int64_t memory_size{0};
  HostInputKind kind{HOST_INPUT_SINGLE};
};

struct ModelIoSemantic {
  std::vector<ModelIoEntry> entries;
  std::set<int64_t> io_offsets;
  uint32_t input_count{0U};
  uint32_t output_count{0U};
};

// 输入合并拷贝的编译期描述：host 输入描述符表，行序与输入索引一致
struct InputMergeSemantic {
  std::vector<HostInputEntry> host_inputs;
};

// Custom Task Callback 刷新：运行期 Tensor 地址来源的最小描述，每项对应一个持久 Tensor。
// 构建期已消解 allocation_id，数组按"全部实际输入、全部实际输出"排列，workspace 不进入该数组。
enum class TensorRefreshSource : uint32_t {
  KeepInitial = 0,  // 保留加载期地址
  ModelInput,       // source_index = 用户输入索引
  ModelOutput,      // source_index = 用户输出索引
  FeatureMap,       // source_index 不使用，offset 相对整块 FM 基址
};

struct TensorRefreshInfo {
  TensorRefreshSource source_type{TensorRefreshSource::KeepInitial};
  uint32_t source_index{0U};  // 用户 I/O 索引；KeepInitial 和 FeatureMap 不使用
  uint64_t offset{0U};        // 相对用户 Tensor 或整块 FM 起点，单位字节
};

struct Om2TensorInfo {
  uint64_t args_offset{0U};
  uint64_t size{0U};
  int32_t data_type{0};
  int32_t format{0};
  std::vector<int64_t> shape_dims;
};

struct ConstInputEntry {
  size_t const_index{0U};
  std::string var_name;
  Om2TensorInfo tensor_info;
};

enum class KernelBinaryKind : int32_t {
  kAicore,
  kAicpu,
  kCustAicpu,
  kAllKernel,
};

struct KernelBinaryRecord {
  KernelBinaryKind kind{KernelBinaryKind::kAicore};
  std::string bin_id;
  std::string kernel_name;
  std::string file_name;
  std::string op_type;
  std::string so_name;
  std::string op_kernel_lib;
  std::string magic;
  uint64_t tiling_key{0U};
  uint32_t func_handle_index{0U};
};

struct KernelRegistrySemantic {
  std::vector<KernelBinaryRecord> binaries;
  std::unordered_map<std::string, uint32_t> func_handle_indices;
};

struct LaunchConfigSemantic {
  uint8_t schedule_mode{0U};
  uint32_t local_memory_size{0U};
  std::string engine_type{"ACL_RT_ENGINE_TYPE_AIC"};
  uint32_t block_dim_offset{0U};
  bool is_block_task_prefetch{false};
  uint8_t is_data_dump{0U};
  int16_t time_out{-1};
};

struct LaunchCallSemantic {
  uint32_t block_dim{0U};
  uint32_t prof_block_dim{0U};  // profiling 上报口径的 block_dim(未归一/mix 编码/tiling_sink 占位)，launch 不使用
  uint32_t stream_id{0U};
  LaunchConfigSemantic config;
  uint32_t func_handle_index{0U};
  uint32_t tf_session_func_handle_index{0U};
};

enum class AddrValueKind : int32_t {
  kInputInstance,
  kOutputInstance,
  kWorkspace,
  kConstTensor,
  kVariable,
  kCustomValue,
  kPlaceholder,
  kLevel1DescPtr,
  kShapeInfoBuffer,
  kOptionalEmpty,
  kFftsAddr,
  kEventAddr,
  kOverflowAddr,
  kTiling,
  kEmptyAddr,
};

struct OpDispatchType {
  enum Value : uint32_t {
    DISPATCH_AICORE = 0,
    DISPATCH_AICPU = 1,
    DISPATCH_EVENT_RECORD = 2,
    DISPATCH_EVENT_WAIT = 3,
    DISPATCH_FUSION_START = 4,
    DISPATCH_FUSION_END = 5,
    DISPATCH_END_GRAPH = 6,
    DISPATCH_LABEL_SET = 7,
    DISPATCH_NOTIFY_RECORD = 8,
    DISPATCH_NOTIFY_WAIT = 9,
    DISPATCH_STREAM_ACTIVE = 10,
    DISPATCH_STREAM_SWITCH = 11,
    DISPATCH_LABEL_GOTO_EX = 12,
    DISPATCH_LABEL_SWITCH_BY_INDEX = 13,
    DISPATCH_BARRIER = 14,
    DISPATCH_CMO = 15,
    DISPATCH_MEMCPY_ASYNC = 16,
    DISPATCH_MEMCPY_ADDR_ASYNC = 17,
    DISPATCH_CMO_ADDR = 18,
    DISPATCH_DSA = 19,
    DISPATCH_KERNEL_EX = 20,
    DISPATCH_CUSTOM_KERNEL = 21,
    DISPATCH_HCCL = 22,
  };

  static std::string ToString() {
    static const char *kNames[] = {"DISPATCH_AICORE",        "DISPATCH_AICPU",
                                   "DISPATCH_EVENT_RECORD",  "DISPATCH_EVENT_WAIT",
                                   "DISPATCH_FUSION_START",  "DISPATCH_FUSION_END",
                                   "DISPATCH_END_GRAPH",     "DISPATCH_LABEL_SET",
                                   "DISPATCH_NOTIFY_RECORD", "DISPATCH_NOTIFY_WAIT",
                                   "DISPATCH_STREAM_ACTIVE", "DISPATCH_STREAM_SWITCH",
                                   "DISPATCH_LABEL_GOTO_EX", "DISPATCH_LABEL_SWITCH_BY_INDEX",
                                   "DISPATCH_BARRIER",       "DISPATCH_CMO",
                                   "DISPATCH_MEMCPY_ASYNC",  "DISPATCH_MEMCPY_ADDR_ASYNC",
                                   "DISPATCH_CMO_ADDR",      "DISPATCH_DSA",
                                   "DISPATCH_KERNEL_EX",     "DISPATCH_CUSTOM_KERNEL",
                                   "DISPATCH_HCCL"};
    std::string code = "enum OpDispatchType : uint32_t {\n";
    for (uint32_t i = 0U; i < sizeof(kNames) / sizeof(kNames[0]); i++) {
      code += "    " + std::string(kNames[i]) + " = " + std::to_string(i) + ",\n";
    }
    code += "    DISPATCH_TYPE_COUNT\n};\n";
    return code;
  }
};

struct AddrSemantic {
  AddrValueKind kind{AddrValueKind::kInputInstance};
  om2::MemoryAppType memory_app{om2::MemoryAppType::kMemoryTypeFix};
  std::string symbol_hint;
  int64_t mem_offset{0};
  uint64_t byte_size{0U};
  uint64_t custom_value{0U};
  uint32_t event_id{0U};
  std::optional<size_t> const_index;
  std::optional<size_t> var_index;
  int64_t compile_state_io_addr_offset{0};
  bool is_reused_from_upstream{false};
  std::optional<std::vector<int64_t>> shape_info;
  std::optional<uint64_t> level1_target_offset;
  uint64_t memory_type{RT_MEMORY_HBM};
  std::optional<uint32_t> ts_index;  // TS 内存块下标，仅 TS 类型的张量有值
  std::optional<Om2TensorInfo> tensor_info;
};

struct ArgsTableEntrySemantic {
  uint64_t table_index{0U};
  uint64_t args_size{0U};
  uint64_t host_offset{0U};
};

struct AicpuArgsSemantic {
  std::vector<uint8_t> args_buffer;
  uint32_t args_size{0U};
};

struct AicpuExtInfoSemantic {
  size_t total_len{0UL};
  int32_t session_info_offset{-1};
  std::vector<uint8_t> serialized_bytes;
};

struct KernelTaskSemantic {
  ModelTaskType task_type{ModelTaskType::MODEL_TASK_KERNEL};
  uint32_t prof_ge_task_type{0U};  // 上报给 profiling 的 MsprofGeTaskType 值
  uint32_t op_impl_mode{0U};       // 算子实现模式(_op_impl_mode_enum 属性原值)，0 表示默认模式
  ccKernelType kernel_type{ccKernelType::INVALID};
  uint64_t tiling_key{0U};
  LaunchCallSemantic launch;
  std::vector<AddrSemantic> input_addrs;
  std::vector<AddrSemantic> output_addrs;
  std::vector<AddrSemantic> workspace_addrs;
  std::vector<AddrSemantic> ordered_arg_values;
  std::optional<ArgsTableEntrySemantic> args_table_entry;
  uint64_t aicpu_task_index{0U};
  std::optional<AicpuArgsSemantic> aicpu_args;
  std::optional<AicpuExtInfoSemantic> aicpu_ext_info;

  // 融合算子信息（来自 OpDesc 属性）
  std::vector<std::string> original_op_names;
  uint64_t input_mem_size = 0U;
  uint64_t output_mem_size = 0U;
  uint64_t workspace_mem_size = 0U;
  uint64_t weight_mem_size = 0U;
};

struct TaskSemanticHeader {
  int64_t op_index{kInvalidOpIndex};
  int64_t op_desc_id{kInvalidOpId};
  std::string op_name;
  std::string op_type;
  uint32_t stream_id{0U};
};

struct ArgsTableSemantic {
  std::vector<ArgsTableEntrySemantic> entries;
  std::vector<std::vector<uint64_t>> host_args_offsets;

  std::vector<om2::ModelArgsSemantic> model_args_semantic;
  std::vector<om2::PlacementToArgsSemantic> task_indexes_to_args_semantic;
  std::vector<std::vector<om2::ModelArgsRefreshInfoSemantic>>
      allocation_ids_to_model_args_refresh_infos_addr_all_semantic;
  std::vector<uint32_t> input_index_to_allocation_ids;

  std::vector<uint32_t> output_index_to_allocation_ids;

  std::vector<std::pair<uint32_t, uint32_t>> refreshable_fm_index_and_allocation_ids;

  std::vector<uint64_t> allocation_base_offsets;

  // 模型是否含 Custom Task Callback 任务。生成器据此条件输出 reserved 池字段、CustomTaskState 集合、
  // 桥接调用与逐轮更新代码；为 false 时生成结果与改动前逐字节一致。
  bool has_reserved_args_table{false};
};

struct Om2CodegenModel {
  std::string model_name;
  std::string artifact_name;
  RuntimeResourceSemantic runtime;
  ModelIoSemantic model_io;
  InputMergeSemantic input_merge;
  KernelRegistrySemantic kernel_registry;
  ArgsTableSemantic args_table;
  std::vector<ConstInputEntry> const_inputs;
  // 变量固化表与权重数据块。由 BuildVarFixupTable 在 var_metas 产出之后、源码生成之前填充。
  VarFixupTable var_fixup;
  uint32_t aicpu_task_count{0U};
  bool is_need_va2pa{false};
  // 离线编译产物（ACL 部署，输入恒为 device）不发射任何 host 输入相关内容
  bool is_offline{false};
};

// host 输入相关内容（类型声明、描述符表、成员，以及 InitInputMergeBuffers / ReleaseInputMergeBuffer /
// ProcessHostInputs 及其调用点）仅在线编译产物且模型含输入时发射；动态模型不经 codegen。
inline bool EmitHostInputCode(const Om2CodegenModel &codegen_model) {
  return !codegen_model.is_offline && (codegen_model.model_io.input_count > 0U);
}

// shape 维度数的上限（与 OpArgInfo.tensor.shape 数组大小一致）
constexpr size_t kShapeMaxDims = 8U;

enum OpArgMemSrcType : uint32_t {
  MEM_SRC_DEVICE = 0U,
  MEM_SRC_SESSION = 1U,
  MEM_SRC_CONST = 2U,
  MEM_SRC_VAR = 3U,
  MEM_SRC_TS = 4U,
};

// OpArgType 枚举 - 与 generated code 中的 OpArgType 保持一致
enum OpArgType : int32_t {
  OP_ARG_INPUT = 0,
  OP_ARG_OUTPUT = 1,
  OP_ARG_WORKSPACE = 2,
  OP_ARG_CONST_TENSOR = 3,
  OP_ARG_LEVEL1_DESC = 4,
  OP_ARG_SHAPE_INFO = 5,
  OP_ARG_CUSTOM_VALUE = 6,
  OP_ARG_PLACEHOLDER = 7,
  OP_ARG_OPTIONAL_EMPTY = 8,
  OP_ARG_FFTS_ADDR = 9,
  OP_ARG_EVENT_ADDR = 10,
  OP_ARG_OVERFLOW_ADDR = 11,
  OP_ARG_TILING = 12,
  OP_ARG_RAW_ADDR = 13,
  OP_ARG_VAR_TENSOR = 14,
};

// 算子参数构建数据 —— TaskCodeBuilder 子类填充后，由 BuildOpArgList() 转换为 OpArgInfo 数组 AST
struct OpArgDesc {
  int32_t type{0};       // OpArgType 枚举值（INPUT/OUTPUT/WORKSPACE/TILING/...）
  uint32_t mem_src{0U};  // 内存来源（OpArgMemSrcType: 0=设备内存，1=session，2=常量，3=变量）
  uint32_t index{0U};
  uint64_t offset{0U};                   // 内存偏移量
  uint64_t size{0U};                     // 数据大小（字节），INPUT/OUTPUT/WORKSPACE 使用
  int32_t data_type{0};                  // 数据类型（INPUT/OUTPUT）
  int32_t format{0};                     // 数据格式（INPUT/OUTPUT）
  std::vector<int64_t> shape_dims;       // shape 维度数组（INPUT/OUTPUT）
  bool has_tensor_info{false};           // 是否有 tensor 元数据（无则不生成 data 字段）
  uint64_t custom_value{0U};             // 自定义值（LEVEL1_DESC/SHAPE_INFO/CUSTOM_VALUE/EVENT_ADDR）
  std::vector<uint8_t> raw_data;         // Tiling 原始二进制数据
  std::vector<int64_t> shape_info_data;  // Shape 信息数据
  uint64_t args_offset{UINT64_MAX};      // args table 内字节偏移
};

struct IoAddrRefreshRecord {
  uint64_t compile_state_io_addr_offset{0U};
  uint64_t host_offset{0U};
};

struct CustomValueEntry {
  uint64_t host_offset;  // 编译期确定的 offset（含 align_offset）
  uint64_t value;        // 编译期确定的写入值
  uint32_t size;         // 4（uint32_t）或 8（uint64_t），编译期确定
};

// 自定义算子 IR 输入/输出的实例化信息（可选输入未传时为 0 个实例，动态输入为实际个数）
struct CustomIrInstanceInfoSemantic {
  uint32_t instance_start{0U};
  uint32_t instance_num{0U};
};

// 自定义算子执行期所需的 IR 原型信息（属性、可选输入、动态输入）
struct CustomKernelSemantic {
  uint32_t ir_inputs_num{0U};
  std::vector<CustomIrInstanceInfoSemantic> input_instance_infos;
  uint32_t ir_outputs_num{0U};
  std::vector<CustomIrInstanceInfoSemantic> output_instance_infos;
  std::vector<uint8_t> attrs;  // 序列化的 IR 属性（RuntimeAttrsDef 布局）
};

struct TaskSemanticContributeContext {
  ModelTaskType task_type;
  const domi::TaskDef &task_def;
  int64_t op_index{kInvalidOpIndex};
  OpDescPtr op_desc;
  const RuntimeResourceSemantic *runtime{nullptr};
  ModelIoSemantic *model_io{nullptr};
  const std::unordered_map<std::string, uint32_t> *func_handle_indices{nullptr};
  const std::unordered_map<int64_t, std::string> *weight_offset_to_varname{nullptr};
  const std::unordered_map<int64_t, std::string> *fileconst_output_offset_to_varname{nullptr};
  const VarAddrRangeMap *var_addr_ranges{nullptr};
  std::unordered_map<int64_t, OpInputEdges> *op_id_to_input_edges{nullptr};
  std::unordered_map<uint32_t, uint32_t> *op_index_to_count_map{nullptr};
  uint64_t *next_args_table_index{nullptr};
  uint64_t *next_host_args_offset{nullptr};
  uint32_t *aicpu_task_count{nullptr};
  const ArgsTableSemantic *args_table{nullptr};  // 只读，供 Custom Task 查询 reserved 段与 allocation 映射
  uint32_t task_index{0U};                       // kOpDefs 稳定下标，运行期按同下标读只读描述
  // TS 张量登记表：以张量在特征内存中的逻辑偏移为 key，value 为 TS 内存块下标。
  // 生产端（MemcpyAsync 的 TS 输出）和消费端（条件节点的 TS 输入）共用同一张表，保证解析到同一块内存。
  std::unordered_map<int64_t, uint32_t> *ts_offset_to_block_index{nullptr};
  std::vector<uint64_t> *ts_block_sizes{nullptr};
};

// 模型级自定义算子相关代码段 codegen 控制
struct CustomCodegenNeeds {
  bool has_eager_task{false};      // 存在 None/Callback 下发形态任务（加载期回调算子 Execute 录制）；
  bool has_callback_task{false};   // 存在 Callback 任务（独占持久状态/Handler/reserved 段专属内容）
  bool has_annotated_task{false};  // 存在 Annotated 直接下发任务（不依赖 Eager 支撑段与 Factory）
  bool has_portable_state{false};  // 存在 Portable 序列化状态（custom_ops binaries 非空；恢复需经 Factory）
};

struct MakefileParams {
  std::string cxx;
  std::string cppflags;
  std::string cxxflags;
  std::string ldflags;
  std::string ldlibs;
  std::string lib_path;
};

}  // namespace ge

#endif  // AIR_CXX_BASE_COMMON_OM2_CODEGEN_TYPES_H_
