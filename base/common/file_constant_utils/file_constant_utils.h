/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef INC_FRAMEWORK_COMMON_FILE_CONSTANT_UTILS_H
#define INC_FRAMEWORK_COMMON_FILE_CONSTANT_UTILS_H

#include <cstdint>
#include <fstream>
#include <map>
#include <string>
#include <vector>
#include "ge_common/ge_common_api_types.h"
#include "ge/ge_api_error_codes.h"
#include "graph/op_desc.h"
#include "graph/ge_tensor.h"
#include "graph/node.h"
#include "common/ge_common/ge_types.h"
#include "graph/manager/graph_external_weight_manager.h"
#include "nlohmann/json.hpp"

namespace ge {
// external_weight option values
constexpr const char *kExternalWeightDisabled = "0";  // 禁用外置权重
constexpr const char *kExternalWeightEnabled = "1";   // 启用外置权重，每个权重单独导出
constexpr const char *kExternalWeightCombined = "2";  // 启用外置权重，所有权重合并导出到同一文件

using ConstNodeWeightHashList = std::vector<std::pair<NodePtr, std::pair<GeTensorPtr, std::string>>>;

/* FileConstant 权重缓冲的内存位置, 决定尾部清零走哪个接口:
 * kDevice: 设备内存, 使用 aclrtMemset;
 * kHost:   主机内存, 使用 memset_s. Host 内存若不是 acl 接口(如 aclrtMallocHost)申请的,
 *          传给 aclrtMemset 属未定义行为, 而 HostMemAllocator 分配的 AlignedPtr 底层是普通 new[].
 */
enum class WeightMemLocation {
  kDevice = 0,  // 设备内存
  kHost = 1,    // 主机内存
};

struct FileIdToFilePath {
  std::string value_bin_file_id;
  std::string value_bin_file_path;
};

struct OptionInfo {
  std::vector<FileIdToFilePath> info;
};

void from_json(const nlohmann::json &j, FileIdToFilePath &info);
void from_json(const nlohmann::json &j, OptionInfo &option_info);

/* FileConstant算子的权重文件路径允许通过三种方式保存和获取:
 * 1.通过可选IR属性file_path直接设置或者获取外置权重文件的路径；
 * 2.通过可选IR属性file_id设置外置权重文件的唯一标识，并通过option ge.exec.value_bins设置file id到file path的映射；
 * 3.通过私有属性location获取外置权重路径，该属性存在于两种场景：
 *   ① parser模块解析onnx模型的外置权重时，权重路径会被写在节点的location属性上；
 *   ② 开启权重外置功能（ge.externalWeight）时，生成的外置权重文件的路径会被写在location属性上。
 */
class FileConstantUtils {
 public:
  /// @brief get file id to file path map from option ge.exec.value_bins
  /// @param [out] file_id_to_path_map
  /// @return Status
  static Status GetFileIdToPathMapFromOption(std::map<std::string, std::string> &file_id_to_path_map);
  static Status CopyOneWeightFromFileWithFilehandler(const void *const curr_dev_ptr, const std::string &file_path,
                                                     const size_t offset, const size_t file_constant_size,
                                                     size_t &left_size, std::ifstream &ifs,
                                                     const bool enforce_range = true,
                                                     const WeightMemLocation mem_loc = WeightMemLocation::kDevice);

  /// @brief check the weight file range [offset, offset + length) and seek to offset
  /// @param [in] ifs opened weight file stream
  /// @param [in] file path, only used for log
  /// @param [in] offset
  /// @param [in] length
  /// @param [out] usable_size actually readable bytes, min(length, file_size - offset)
  /// @param [in] enforce_range whether the file must contain the whole [offset, offset + length)
  /// @return Status
  static Status CheckAndSeekWeightFile(std::ifstream &ifs, const std::string &file_path, const size_t offset,
                                       const size_t length, size_t &usable_size, const bool enforce_range = true);

  /// @brief load one weight from file to device memory
  /// @param [in] fileconstant memory addr on device
  /// @param [in] file path
  /// @param [in] offset
  /// @param [in] weight size
  /// @param [in] fileconstant memory size
  /// @param [in] enforce_range see CheckAndSeekWeightFile
  /// @param [in] mem_loc memory location of curr_dev_ptr, decides how the uncovered tail is cleared
  /// @return Status
  static Status CopyOneWeightFromFile(const void *const curr_dev_ptr, const std::string &file_path, const size_t offset,
                                      const size_t file_constant_size, size_t &left_size,
                                      const bool enforce_range = true,
                                      const WeightMemLocation mem_loc = WeightMemLocation::kDevice);

  /// @brief get weight file path
  /// @param [in] op_desc
  /// @param [in] file_id_to_path_map
  /// @param [out] file_path
  /// @param [out] offset
  /// @param [out] length
  /// @return Status
  static Status GetFilePath(const OpDescPtr &op_desc, const std::map<std::string, std::string> &file_id_to_path_map,
                            std::string &file_path, size_t &offset, size_t &length);

  /// @brief get fileconstant info
  /// @param [in] op_desc
  /// @return fileconstant info
  static FileConstantInfo GetFileConstantInfo(const OpDescPtr &op_desc);

  /// @brief get dir name to save external weight from om path
  /// @param [in] om_path
  /// @param [out] file_constant_weight_dir
  /// @return Status
  static Status GetExternalWeightDirFromOmPath(const std::string &om_path, string &file_constant_weight_dir);

  /// @brief get dir name to save external weight from model data
  /// @param [in] model_data
  /// @param [out] file_constant_weight_dir
  /// @return Status
  static Status GetExternalWeightDir(const ge::ModelData &model_data, string &file_constant_weight_dir);

  /// @brief set absolute file path for one fileconstant node
  /// @param [in] op_desc
  /// @param [in] weight_dir
  /// @return Status
  static Status SetExternalPath(const OpDescPtr &op_desc, const std::string &weight_dir);

  /// @brief set absolute file path for all fileconstant nodes in graph
  /// @param [in] compute_graph
  /// @param [in] weight_dir
  /// @return Status
  static Status SetExternalPath(const ComputeGraphPtr &compute_graph, const std::string &weight_dir);

  /// @brief load one weight from file to host memory
  /// @param [in] file_path
  /// @param [in] offset
  /// @param [in] file_length
  /// @param [in] bin_buff
  /// @return Status
  static Status ReadExternalWeightFromFile(const std::string &file_path, const size_t offset, const size_t file_length,
                                           char_t *const bin_buff);

  /// @brief convert all fileconstant nodes to const nodes in graph
  /// @param [in] compute_graph
  /// @return Status
  static Status ConvertFileConstToConst(const ComputeGraphPtr &compute_graph);

  /// @brief convert single fileconstant to const
  /// @param [in] fileconstant node
  /// @return Status
  static Status ConvertFileConstToConst(const NodePtr &node);

  /// @brief convert all const nodes to fileconstant nodes in graph
  /// @param [in] compute_graph
  /// @param [in] all_in_one
  /// @return Status
  static Status ConvertConstToFileConst(const ComputeGraphPtr &compute_graph, bool all_in_one = false);

  /// @brief convert single const to fileconstant
  /// @param [in] const node
  /// @return Status
  static Status ConvertConstToFileConst(const NodePtr &node);

  /// @brief get const nodes with weight and hash in deterministic traversal order
  /// @param [in] compute_graph
  /// @return ConstNodeWeightHashList
  static ConstNodeWeightHashList GetAllConstNodesAndWeightHash(const ComputeGraphPtr &compute_graph);

  /// @brief move weight files from tmp_weight to om_path/weight
  /// @param [in] compute_graph
  /// @param [in] om_path
  /// @return Status
  static Status ChangeFilePath(const ComputeGraphPtr &compute_graph, const std::string &om_path);

  /// @brief change file path attrs for main and fallback graphs, then move weight files once
  /// @param [in] main_graph main execution body graph
  /// @param [in] fallback_graph fallback execution body graph, may be nullptr
  /// @param [in] om_path om output path
  /// @return Status
  static Status ChangeFilePath(const ComputeGraphPtr &main_graph, const ComputeGraphPtr &fallback_graph,
                               const std::string &om_path);

  // Rewrite locations and collect the relocation plan without moving source files.
  static Status CollectFilePathChange(const ComputeGraphPtr &compute_graph, const std::string &om_path,
                                      std::map<std::string, std::string> &old_file_to_new_file);

  /// @brief move external weight files according to path mapping
  /// @param [in] old_file_to_new_file
  /// @return Status
  static Status MoveExternalWeightFiles(const std::map<std::string, std::string> &old_file_to_new_file);

  /// @brief get tmp weight dir
  /// @param [in] pid
  /// @param [in] session_id
  /// @return string
  static std::string GetTmpWeightDir(const int32_t pid, const uint64_t session_id);

  /// @brief set weight file path to attr location(private attribute)
  /// @param [in] op_desc
  /// @param [in] file_path
  /// @param [in] offset
  /// @param [in] length
  /// @return void
  static void SetFileConstantPath(const OpDescPtr &op_desc, const std::string &file_path, const int64_t offset = 0,
                                  const int64_t length = 0);

  /// @brief refresh relative weight file path for fileconstant
  /// @param [in] compute_graph
  /// @return Status
  static Status RefreshRelativePath(const ComputeGraphPtr &compute_graph);

 private:
  friend class ExternalWeightManager;

  /// @brief append state of one combined weight file, used to rollback on later failures
  struct OneFileAppendContext {
    bool appended = false;      // whether this batch appended new bytes
    size_t original_eof = 0UL;  // file size before this batch appended
    std::string weight_path;    // the combined file this batch wrote to
  };

  /// @brief resolved location of one unique weight hash within this batch
  struct WeightLocation {
    std::string path;
    size_t offset = 0UL;
  };

  /// @brief convert const to fileconstant
  /// @param [in] const_to_weight_hash_list
  /// @param [in] weight_dir
  /// @param [in,out] meta used as hint of last combined location of each hash, updated on success
  /// @param [in] all_in_one
  /// @param [in,out] append_ctx records append state for rollback of combined mode
  /// @return Status
  static Status ConvertToFileConstants(const ConstNodeWeightHashList &const_to_weight_hash_list,
                                       const std::string &weight_dir, FileConstantMeta &meta, const bool all_in_one,
                                       OneFileAppendContext &append_ctx);
  /// @brief save all const weight to separate files with multi threads, mode 1 only,
  ///        never reads or writes the meta maps
  /// @param [in] const_to_weight_hash_list
  /// @param [in] weight_dir
  /// @param [out] locations resolved weight locations of this batch, only source of node attrs
  /// @return Status
  static Status SaveWeightToFileWithReuse(const ConstNodeWeightHashList &const_to_weight_hash_list,
                                          const std::string &weight_dir,
                                          std::map<std::string, WeightLocation> &locations);
  /// @brief save all const weight to one combined file, mode 2 only, reuses a recorded interval
  ///        only when path/alignment/range/bytes all verify
  /// @param [in] const_to_weight_hash_list
  /// @param [in] weight_dir
  /// @param [in,out] meta hint of last combined location of each hash, updated on success
  /// @param [out] locations resolved weight locations of this batch, only source of node attrs
  /// @param [in,out] append_ctx records append state for rollback
  /// @return Status
  static Status SaveWeightToOneFileWithReuse(const ConstNodeWeightHashList &const_to_weight_hash_list,
                                             const std::string &weight_dir, FileConstantMeta &meta,
                                             std::map<std::string, WeightLocation> &locations,
                                             OneFileAppendContext &append_ctx);
  static Status ResolveCombinedWeightReuse(const std::string &weight_path,
                                           const std::map<std::string, GeTensorPtr> &candidates,
                                           const FileConstantMeta &meta,
                                           std::map<std::string, WeightLocation> &locations,
                                           std::map<std::string, GeTensorPtr> &to_append);
  static Status AlignCombinedWeightEof(std::ofstream &ofs, const OneFileAppendContext &append_ctx, size_t &offset);
  static Status AppendCombinedWeights(const std::map<std::string, GeTensorPtr> &to_append,
                                      std::map<std::string, WeightLocation> &locations,
                                      OneFileAppendContext &append_ctx);

  /// @brief collect unique weight candidates of this batch, same hash with different bytes fails
  /// @param [in] const_to_weight_hash_list
  /// @param [out] candidates hash -> first tensor of this hash
  /// @return Status
  static Status CollectUniqueWeightCandidates(const ConstNodeWeightHashList &const_to_weight_hash_list,
                                              std::map<std::string, GeTensorPtr> &candidates);

  /// @brief write weight data with padding to align 512 bytes
  /// @param [in,out] ofs
  /// @param [in] weight_data_ptr
  /// @param [in] size
  /// @param [in,out] offset
  /// @return Status
  static Status WriteWeightWithPadding(std::ofstream &ofs, const uint8_t *weight_data_ptr, const size_t size,
                                       size_t &offset);

  /// @brief change all fileconstant nodes attr location in graph
  /// @param [in] compute_graph
  /// @param [in] om_path
  /// @param [out] old_file_to_new_file
  /// @return Status
  static Status ChangeFilePathAttr(const ComputeGraphPtr &compute_graph, const std::string &om_path,
                                   std::map<std::string, std::string> &old_file_to_new_file);

  /// @brief move weight file from old path to new path
  /// @param [in] old_file_to_new_file
  /// @return Status
  static Status MoveFilePath(const std::map<std::string, std::string> &old_file_to_new_file);

  /// @brief get dir_name + file_name
  /// @param [in] dir_name
  /// @param [in] file_name
  /// @param [out] full_name
  /// @return void
  static void GetValidFullPath(const std::string &dir_name, const std::string &file_name, std::string &full_name);
};
}  // namespace ge

#endif  // INC_FRAMEWORK_COMMON_FILE_CONSTANT_UTILS_H
