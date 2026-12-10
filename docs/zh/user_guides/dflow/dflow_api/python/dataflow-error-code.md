# DataFlow错误码

DataFlow错误码含义如下。

| 返回码 | 含义 | 解决方法 |
| --- | --- | --- |
| PARAM_INVALID=145000U | 参数校验无效 | 结合具体接口和日志找到不符合校验规则的参数，请按照资料或结合日志提示进行修改。 |
| SHAPE_INVALID=145021U | 输入tensor的shape异常 | 请结合日志修改输入的shape。 |
| DATATYPE_INVALID=145022U | 输入tensor的datatype异常 | 请结合日志修改输入的datatype。 |
| NOT_INIT=145001U | dataflow未初始化 | 请参照资料和样例代码在使用dataflow接口前先调用[init](dataflow-init.md)接口。 |
| INNER_ERROR=545000U | Python层内部错误 | 该错误码为底层GE、AscendCL内部错误的透传，请查看Host侧应用日志（`$HOME/ascend/log/debug/plog`目录下本次运行产生的所有`plog-*.log`）中报错时间点的第一条ERROR日志，根据日志提示进行排查。 |
| FAILED=0xFFFFFFFF | C++层内部错误 | 该错误码是C++编译、部署或执行失败的统一返回值，原始错误码仅记录在日志中。构造FlowGraph报错时，请检查驱动固件与CANN是否安装正确，并执行`npu-smi info`检查设备状态；feed报错时，请在Host侧应用日志（`$HOME/ascend/log/debug/plog`目录下本次运行产生的所有`plog-*.log`）中检索`compile graph failed`或`Load flow model failed`，按其附近的ERROR日志提示进行处理。 |
| SUCCESS=0 | 执行成功 | - |
