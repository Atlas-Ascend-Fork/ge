# Basic Functions

<!-- md-trans-meta sourceCommit=728dfd924485a36434a66fbaae36ad36ba4e2639 translatedAt=2026-12-07T06:49:14.773Z pushedAt=2026-12-16T02:04:46.506Z nl=2 -->

## INPUT\_FORMAT

Input data format. The actual value corresponding to this parameter is the `input_format` option.

**Parameter values:**

NCHW, NHWC, ND, NCDHW, and NDHWC formats are supported.

**Configuration example:**

```c++
{ge::ir_option::INPUT_FORMAT, "NHWC"}
```

If AIPP is enabled simultaneously, the input image data must be arranged in NHWC during inference. In this scenario, the data format specified by the INPUT\_FORMAT parameter does not take effect.

> [!NOTE]
> This parameter applies only to dynamic batch\_size, dynamic resolution, and dynamic dimension scenarios.
> In the above scenarios, INPUT\_FORMAT must be set and must be consistent with the format of all Data operators. Otherwise, model compilation fails.

**Applicable Products:**

Supported on all chips.

## INPUT\_FP16\_NODES

Specifies the name of the input node whose input data type is FP16. The actual value corresponding to this parameter is the `ge.INPUT_NODES_SET_FP16` option.

For example: "node\_name1;node\_name2". The specified nodes must be enclosed in double quotation marks, and nodes are separated by semicolons. If this parameter is configured, the INSERT\_OP\_FILE parameter cannot be used simultaneously for the same input node.

Configuration Example:

```c++
{ge::ir_option::INPUT_FP16_NODES, "node_name1;node_name2"}
```

**Applicable Products:**

Supported on all chips.

## INSERT\_OP\_FILE

Configuration file path of the input preprocessing operator, for example, the Aipp operator. For detailed usage of this parameter, see [More Features \> AIPP](../../../../../user_guides/graph_dev/more_features/AIPP.md). The actual value corresponding to this parameter is the `ge.insertOpFile` option.

If this parameter is configured, the INPUT\_FP16\_NODES parameter cannot be used simultaneously for the same input node.

Configuration file path: supports uppercase and lowercase letters, digits, and underscores. File name: supports uppercase and lowercase letters, digits, underscores, and periods \(.\)

**Configuration example:**

```c++
{ge::ir_option::INSERT_OP_FILE, "/home/test/aipp.cfg"}
```

The content of the configuration file is as follows:

```textproto
aipp_op {
    aipp_mode:static
    input_format:YUV420SP_U8
    csc_switch:true
    var_reci_chn_0:0.00392157
    var_reci_chn_1:0.00392157
    var_reci_chn_2:0.00392157
}
```

> [!NOTE]
>
> For detailed description of the configuration file, see *[ATC Offline Model Compilation Tool](../../../../../user_guides/atc_tools/README.md)*.

<!-- @ref: ge/res/docs/zh/api/graph_engine_api/cpp/ge/aclgrphBuildModel_config_params/basic_functions_res.md#id3 -->

**Applicable Products:**

<!-- npu="950" id8 -->
- Ascend 950PR&950DT products: Supported
<!-- end id8 -->
<!-- npu="A3" id9 -->
- Atlas A3 products: Supported
<!-- end id9 -->
<!-- npu="910b" id10 -->
- Atlas A2 products: Supported
<!-- end id10 -->
<!-- npu="310b" id11 -->
- Atlas 200I/500 A2 inference products: Supported
<!-- end id11 -->
<!-- npu="310p" id12 -->
- Atlas inference products: Supported
<!-- end id12 -->
<!-- npu="910" id13 -->
- Atlas training products: Supported
<!-- end id13 -->
<!-- @ref: ge/res/docs/zh/api/graph_engine_api/cpp/ge/aclgrphBuildModel_config_params/basic_functions_res.md#id2 -->

## OFFLINE\_MODE

Offline model format. The actual value corresponding to this parameter is the `ge.offlineMode` option.

**Parameter values:**

- 0: (default) \*.om format.
- 7: \*.om2\* format. **This value is an experimental feature and is not supported for use in production environments. It will be released as a formal feature in a later version.** The differences between the \*.om2 model and the \*.om model are as follows:

  - \*.om2: \*.om2 uses a structured archive form based on the ZIP protocol. The model file can be directly decompressed and repackaged in both Linux and Windows environments. The model uses a directory-based internal organization, storing the model structure description, weight data, operator binary, and graph-level scheduling code separately, which gives the model content a structural basis that is inspectable, executable, and analyzable. For detailed internal structure description, see the om2 model internal structure. \*.om2 supports layered pruning to adapt to different deployment scenarios:
    - Deliverable pruning: based on whether the model has a static shape or a dynamic shape **(currently only static shape is supported)**, the required execution dependencies and operator deliverables can be selectively packaged in \*.om2, avoiding redundant content and improving packaging efficiency and deployment flexibility.
    - Debug information pruning: the debug information in the model can be saved independently. In deployment scenarios, debug information is stripped by default to reduce the size. In the debugging stage, a model version containing complete debug information can be generated to facilitate troubleshooting.

  - \*.om: a monolithic binary file generated by the graph compiler after optimizing the original model. The model structure information, operator binary, and weight data are encapsulated in the same file, and its internal organization and partition structure are not publicly disclosed. Because the model content lacks a splittable structural interface, its components cannot be independently inspected, replaced, or analyzed.

    Compared with \*.om, \*.om2 reduces runtime model parsing operations (such as structure deserialization) and the construction of scheduling data structures during the loading stage, thereby effectively reducing loading latency. In typical model scenarios, the loading time is significantly reduced. In the execution stage, the performance remains comparable to \*.om.

**Configuration example:**

```c++
{ge::ir_option::OFFLINE_MODE, "0"}
```

**Applicable Products:**

Supported on all chips.

## OP\_NAME\_MAP

Path and file name of the mapping configuration file for extended operators (non-standard operators). Because an extended operator may have different functions in different networks, the mapping from this extended operator to the extended operator actually executed in a specific network can be specified. The actual value corresponding to this parameter is the `op_name_map` option.

In a Caffe network, layers that have the same type name but different computation functions, such as the DetectionOutput layer, must use operator mapping to specify detection operator types such as FSRDetectionOutput and SSDDetectionOutput. Otherwise, the generated offline model fails to execute.

This parameter applies only to the Caffe framework.

Path and file name: supports uppercase and lowercase letters (a-z, A-Z), digits (0-9), underscores (\_), hyphens (-), periods (.), and Chinese characters.

**Configuration example:**

```c++
{ge::ir_option::OP_NAME_MAP, "/home/test/opname_map.cfg"}
```

The content of the extended operator mapping configuration file is as follows:

```text
OpA:Network1OpA
```

**Applicable Products:**

<!-- @ref: ge/res/docs/zh/api/graph_engine_api/cpp/ge/aclgrphBuildModel_config_params/basic_functions_res.md#id1 -->

<!-- npu="950" id1 -->
- Ascend 950PR&950DT products: Not supported
<!-- end id1 -->
<!-- npu="A3" id2 -->
- Atlas A3 products: Not supported
<!-- end id2 -->
<!-- npu="910b" id3 -->
- Atlas A2 products: Not supported
<!-- end id3 -->
<!-- npu="310b" id4 -->
- Atlas 200I/500 A2 inference products: Supported
<!-- end id4 -->
<!-- npu="310p" id5 -->
- Atlas inference products: Supported
<!-- end id5 -->
<!-- npu="910" id6 -->
- Atlas training products: Supported
<!-- end id6 -->

## OUTPUT\_TYPE

Network output data type. The actual value corresponding to this parameter is the `ge.outputDatatype` option.

**Parameter values:**

- FP32: recommended for classification networks and detection networks.
- FP16: recommended for classification networks and detection networks. It is usually used in the scenario where the output of one network serves as the input of another network.
- UINT8: recommended for image super-resolution networks, providing better inference performance.
- INT8
- UINT16
- INT16
- UINT32
- INT32
- UINT64
- INT64
- DOUBLE
<!-- npu="950" id15 -->
- HIF8: only the Ascend 950PR&950DT product series supports this type.
- FP8E5M2: only the Ascend 950PR&950DT product series supports this type.
- FP8E4M3FN: only the Ascend 950PR&950DT product series supports this type.
<!-- end id15 -->

After model compilation, the above data types are presented in the corresponding \*.om model file as follows:

- DT\_FLOAT
- DT\_FLOAT16
- DT\_UINT8
- DT\_INT8
- DT\_UINT16
- DT\_INT16
- DT\_UINT32
- DT\_INT32
- DT\_UINT64
- DT\_INT64
- DT\_DOUBLE
<!-- npu="950" id16 -->
- DT\_HIFLOAT8
- DT\_FLOAT8\_E5M2
- DT\_FLOAT8\_E4M3FN
<!-- end id16 -->

**Configuration example:**

```c++
{ge::ir_option::OUTPUT_TYPE, "FP32"}
```

**Parameter value constraints:**

- If no specific data type is specified, the data type of the operator output by the last layer of the original network model prevails.
- If a type is specified, the type specified by this parameter prevails.

**Applicable Products:**

Supported on all chips.
