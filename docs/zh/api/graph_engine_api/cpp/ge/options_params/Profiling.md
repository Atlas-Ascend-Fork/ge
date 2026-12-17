# Profiling

## ge.exec.profilingMode

是否开启Profiling功能。

- 1：开启Profiling功能，从ge.exec.profilingOptions读取Profiling的采集选项。
- 0：（默认值）关闭Profiling功能。

**配置示例**：

```c++
{"ge.exec.profilingMode", "0"};
```

**必选/可选**：可选

**生效级别**：全局

## ge.exec.profilingOptions

Profiling配置选项。

**参数取值**：

请参见《[环境变量参考](https://gitcode.com/cann/docs/blob/master/docs/zh/env-vars/README.md)》中`PROFILING_OPTIONS`的取值。

**配置示例**：

```c++
std::map<ge::AscendString, ge::AscendString> ge_options = {{"ge.exec.deviceId", "0"},
                                  {"ge.graphRunMode", "1"},
                                  {"ge.exec.profilingMode", "1"},
                                  {"ge.exec.profilingOptions", R"({"output":"/tmp/profiling","training_trace":"on","fp_point":"resnet_model/conv2d/Conv2Dresnet_model/batch_normalization/FusedBatchNormV3_Reduce","bp_point":"gradients/AddN_70"})"}};
```

**必选/可选**：可选

**生效级别**：全局
