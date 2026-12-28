# aclCompileOpt

## 定义

```c
typedef enum {
    ACL_PRECISION_MODE,           // 网络模型的算子精度模式
    ACL_AICORE_NUM,               // 模型编译时使用的AI Core数量
    ACL_AUTO_TUNE_MODE,           // 算子的自动调优模式
    ACL_OP_SELECT_IMPL_MODE,      // 选择算子是高精度实现还是高性能实现
    ACL_OPTYPELIST_FOR_IMPLMODE,  // 列举算子类型的列表，该列表中的算子使用ACL_OP_SELECT_IMPL_MODE指定的模式
    ACL_OP_DEBUG_LEVEL,           // TBE算子编译debug功能开关
    ACL_DEBUG_DIR,                // 保存模型转换、网络迁移过程中算子编译生成的调试相关过程文件的路径，包括算子.o/.json/.cce等文件。
    ACL_OP_COMPILER_CACHE_MODE,   // 算子编译磁盘缓存模式
    ACL_OP_COMPILER_CACHE_DIR,    // 算子编译磁盘缓存的目录
    ACL_OP_PERFORMANCE_MODE,      // 通过该选项设置是否按照算子执行高性能的方式编译算子
    ACL_OP_JIT_COMPILE,           // 选择是在线编译算子，还是使用已编译的算子二进制文件
    ACL_OP_DETERMINISTIC,         // 是否开启确定性计算
    ACL_CUSTOMIZE_DTYPES,         // 模型编译时自定义某个或某些算子的计算精度
    ACL_OP_PRECISION_MODE,        // 指定算子内部处理时的精度模式，支持指定一个算子或多个算子。
    ACL_ALLOW_HF32,               // hf32是AI处理器推出的专门用于算子内部计算的精度类型。
    ACL_PRECISION_MODE_V2,        // 网络模型的算子精度模式，相比ACL_PRECISION_MODE选项，ACL_PRECISION_MODE_V2是新版本中新增的，精度模式更多，同时原有精度模式选项值语义更清晰，便于理解
    ACL_OP_DEBUG_OPTION           // 当前仅支持配置为oom，表示开启Global Memory访问越界检测
} aclCompileOpt;
```

## ACL\_PRECISION\_MODE取值说明

用于配置网络模型的算子精度模式。如果不配置该编译选项，默认采用allow\_fp32\_to\_fp16。

详细取值说明请参见《[ATC离线模型编译工具](https://gitcode.com/cann/ge/blob/master/docs/zh/user_guides/atc_tools/README.md)》中的precision_mode参数说明。

## ACL\_AICORE\_NUM取值说明

用于配置模型编译时使用的AI Core数量。

详细取值说明请参见《[ATC离线模型编译工具](https://gitcode.com/cann/ge/blob/master/docs/zh/user_guides/atc_tools/README.md)》中的aicore_num参数说明。

## ACL\_AUTO\_TUNE\_MODE取值说明

用于配置算子的自动调优模式。**该参数后续废弃，请勿配置，否则后续版本可能存在兼容性问题。**

## ACL\_OP\_SELECT\_IMPL\_MODE取值说明

用于选择算子是高精度实现还是高性能实现。如果不配置该编译选项，默认采用high\_precision。

详细取值说明请参见《[ATC离线模型编译工具](https://gitcode.com/cann/ge/blob/master/docs/zh/user_guides/atc_tools/README.md)》中的op_select_implmode参数说明。

## ACL\_OPTYPELIST\_FOR\_IMPLMODE取值说明

通过ACL\_OPTYPELIST\_FOR\_IMPLMODE选项设置算子类型的列表（多个算子使用英文逗号进行分隔），与ACL\_OP\_SELECT\_IMPL\_MODE选项配合使用，设置列表中的算子通过高精度实现或高性能实现。

## ACL\_OP\_DEBUG\_LEVEL取值说明

用于配置TBE算子编译debug功能开关。

详细取值说明请参见《[ATC离线模型编译工具](https://gitcode.com/cann/ge/blob/master/docs/zh/user_guides/atc_tools/README.md)》中的op_debug_level参数说明。

## ACL\_DEBUG\_DIR取值说明

用于配置保存模型转换、网络迁移过程中算子编译生成的调试相关过程文件的路径（默认路径：执行应用的当前路径/kernel\_meta），包括算子.o/.json/.cce等文件。具体生成哪些文件以ACL\_OP\_DEBUG\_LEVEL选项设置的取值为准。

路径支持大小写字母（a-z，A-Z）、数字（0-9）、下划线（\_）、中划线（-）、句点（.）、中文字符。

关于配置算子编译文件的缓存目录，除此处设置枚举值的方式，还可以配置环境变量ASCEND\_WORK\_PATH，几种方式的优先级为：本节设置枚举值的方式 \> 设置环境变量 \> 默认路径。环境变量的详细配置说明请参见《环境变量参考》。

## ACL\_OP\_COMPILER\_CACHE\_MODE取值说明

用于配置算子编译磁盘缓存模式。该编译选项需要与ACL\_OP\_COMPILER\_CACHE\_DIR配合使用。

详细取值说明请参见《[ATC离线模型编译工具](https://gitcode.com/cann/ge/blob/master/docs/zh/user_guides/atc_tools/README.md)》中的op_compiler_cache_mode参数说明。

## ACL\_OP\_COMPILER\_CACHE\_DIR取值说明

用于配置算子编译文件的缓存目录（默认路径：$HOME/atc\_data）。该编译选项需要与ACL\_OP\_COMPILER\_CACHE\_MODE配合使用。

路径支持大小写字母（a-z，A-Z）、数字（0-9）、下划线（\_）、中划线（-）、句点（.）、中文字符。

如果设置了ACL\_OP\_DEBUG\_LEVEL编译选项，则只有编译选项值为0才会启用编译缓存功能，其它取值禁用编译缓存功能。

关于配置算子编译文件的缓存目录，除此处设置枚举值的方式，还可以配置环境变量ASCEND\_CACHE\_PATH，几种方式的优先级为：本节设置枚举值的方式 \> 设置环境变量 \> 默认路径。环境变量的详细配置说明请参见《[环境变量参考](https://gitcode.com/cann/docs/blob/master/docs/zh/env-vars/README.md)》。

## ACL\_OP\_PERFORMANCE\_MODE取值说明

通过该选项设置是否按照算子执行高性能的方式编译算子。**该参数已废弃，请勿配置，否则后续版本可能存在兼容性问题。**

取值范围：

- normal：算子编译时按照编译性能最高的方式进行编译。默认采用该方式。
- high：算子编译时应该按照算子执行性能最好的方式去泛化编译。

## ACL\_OP\_JIT\_COMPILE取值说明

选择是在线编译算子，还是使用已编译的算子二进制文件。

取值范围：

- enable：在线编译算子，系统根据得到的算子信息进行优化，从而编译出运行性能更优的算子。固定Shape网络场景下，建议设置为enable。
- disable：优先查找系统中的已编译好的算子二进制文件，如果能查找到，则不再编译算子，编译性能更优；如果查找不到，则再编译算子。动态Shape网络场景下，建议设置为disable。

各产品型号的默认值不同：

<!-- npu="960,950,A3,910b" id8 -->
对于Ascend 960DT系列产品、Ascend 950PR&950DT系列产品、Atlas A3系列产品、Atlas A2系列产品，该选项默认值为disable。
<!-- end id8 -->

<!-- npu="910,310p,310b" id11 -->
对于Atlas 200I/500 A2推理产品、Atlas训练系列产品、Atlas推理系列产品，该选项默认值为enable。
<!-- end id11 -->

<!-- npu="950,A3,910b,910,310p,310b" id17 -->
若本参数的取值为disable，则需要安装算子二进制文件包，请参见《[CANN软件安装](https://www.hiascend.com/document/detail/zh/CANNCommunityEdition/latest/softwareinst/instg/instg_0000.html?OS=openEuler&InstallType=netyum)》。
<!-- end id17 -->

<!-- @ref: ge/res/docs/zh/api/graph_engine_api/c/acl/aclCompileOpt_res.md#id2 -->

## ACL\_OP\_DETERMINISTIC取值说明

是否开启确定性计算。

- 0：默认值，不开启确定性计算。配置该选项时，算子在相同的硬件和输入下，多次执行的结果可能不同。这个差异的来源，一般是因为在算子实现中，存在异步的多线程执行，会导致浮点数累加的顺序变化。
- 1：开启确定性计算。配置该选项时，算子在相同的硬件和输入下，多次执行将产生相同的输出。但启用确定性计算往往导致算子执行变慢。

通常建议不开启确定性计算，因为确定性计算往往会导致算子执行变慢，进而影响性能。当发现模型多次执行结果不同，或者是进行精度调优时，可开启确定性计算，辅助模型调试、调优。

## ACL\_CUSTOMIZE\_DTYPES取值说明

\*.cfg配置文件路径，包含文件名，配置文件中列举需要指定计算精度的算子名称或算子类型，每个算子单独一行。通过该配置，在模型编译时，可自定义某个或某些算子的计算精度。

详细取值说明请参见《[ATC离线模型编译工具](https://gitcode.com/cann/ge/blob/master/docs/zh/user_guides/atc_tools/README.md)》中的customize_dtypes参数说明。

## ACL\_OP\_PRECISION\_MODE

设置算子精度模式的配置文件（.ini格式）路径以及文件名，路径和文件名：支持大小写字母（a-z，A-Z）、数字（0-9）、下划线（\_）、中划线（-）、句点（.）、中文字符.


详细取值说明请参见《[ATC离线模型编译工具](https://gitcode.com/cann/ge/blob/master/docs/zh/user_guides/atc_tools/README.md)》中的op_precision_mode参数说明。

## ACL\_ALLOW\_HF32取值说明

算子内部计算时是否允许HF32类型替换FP32类型，true允许，false不允许，当前版本该配置仅针对Conv类算子与Matmul类算子生效。默认针对Conv类算子，启用FP32转换为HF32；默认针对Matmul类算子，关闭FP32转换为HF32。

HF32是AI处理器推出的专门用于算子内部计算的单精度浮点类型，与其他常用数据类型的比较如下图所示。HF32与FP32支持相同的数值范围，但尾数位精度（11位）却接近FP16（10位）。通过降低精度让HF32单精度数据类型代替原有的FP32单精度数据类型，可大大降低数据所占空间大小，实现性能的提升。

![](figures/zh-cn_image_0000002550155921.png)

## ACL\_PRECISION\_MODE\_V2取值说明

网络模型的算子精度模式，如果不配置该编译选项，默认采用fp16。

相比ACL\_PRECISION\_MODE选项，ACL\_PRECISION\_MODE\_V2是新版本中新增的，精度模式选项值语义更清晰，便于理解。


详细取值说明请参见《[ATC离线模型编译工具](https://gitcode.com/cann/ge/blob/master/docs/zh/user_guides/atc_tools/README.md)》中的precision_mode_v2参数说明。

## ACL\_OP\_DEBUG\_OPTION取值说明

当前仅支持配置为oom，表示开启算子编译阶段的Global Memory访问越界检测。

编译算子前调用aclSetCompileopt接口将ACL\_OP\_DEBUG\_OPTION配置为oom，同时配合调用aclrtCtxSetSysParamOpt接口（作用域是Context）或aclrtSetSysParamOpt接口（作用域是进程）将ACL\_OPT\_ENABLE\_DEBUG\_KERNEL配置为1，开启Global Memory访问越界检测，这时执行算子过程中，若从Global Memory中读写数据（例如读算子输入数据、写算子输出数据等）出现内存越界，则会返回“EZ9999”错误码，表示存在算子AI Core Error问题。
