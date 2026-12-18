# --input\_hint\_shape

## 产品支持情况

<!-- npu="960" id1 -->
- Ascend 960DT系列产品：支持
<!-- end id1 -->
<!-- npu="950" id2 -->
- Ascend 950PR&950DT系列产品：支持
<!-- end id2 -->
<!-- npu="A3" id3 -->
- Atlas A3系列产品：支持
<!-- end id3 -->
<!-- npu="910b" id4 -->
- Atlas A2系列产品：支持
<!-- end id4 -->
<!-- npu="310b" id5 -->
- Atlas 200I/500 A2推理产品：不支持
<!-- end id5 -->
<!-- npu="310p" id6 -->
- Atlas推理系列产品：不支持
<!-- end id6 -->
<!-- npu="910" id7 -->
- Atlas训练系列产品：不支持
<!-- end id7 -->

## 功能说明

自动融合离线编译场景，设置动态shape模型输入数据的shape提示信息（hint shape）。

原始模型输入数据的shape不固定（动态shape）时，模型转换阶段无法获取输入的具体shape。通过该参数按输入节点的index指定shape提示信息，模型转换时以该shape作为对应输入的提示shape，参与编译期的shape推导；模型实际执行时，仍按运行期输入的真实shape执行。

hint shape是模型编译时用户传入的一个提示shape值。如下图所示，模型中Data0、Data1和Data2的部分维度未知，但在模型执行时，用户会传入具有静态shape的输入Tensor。例如，在编译下图时，Data0的shape为[2, 3, 4, 2]，Data1的shape为[2, 3, 1, 2]，Data2的shape为[2, 3, 1, 2]；因此，在编译模型时，s0的hint值为2，s1的hint值为3，s2的hint值为4，s3的hint值为2，s4的hint值为1。

![hint值示意图](../figures/hint_value_diagram.png)

设置自动融合环境变量后，配置该参数，模型编译时可以进入AutoFuse自动融合流程，ATC工具与自动融合功能交互流程如下图所示，

![ATC工具与自动融合功能交互流程](../figures/autofusion_in_atc.png)

1. 调用框架Parser功能，将主流框架的模型解析为CANN支持的Graph图结构。
2. 图编译阶段会解析ATC工具传入的`--input_hint_shape`参数和`--input_hint_value`，然后进入AutoFuse自动融合符号化推导流程。

自动融合环境变量设置以及详细原理介绍请参见“《[图开发](https://www.hiascend.com/document/detail/zh/canncommercial/900/programug/graphdevg/atlasag_25_0081.html)》>编程指南 > AutoFuse自动融合”。

## 关联参数

- 该参数不能与[--dynamic\_batch\_size](--dynamic_batch_size.md)、[--dynamic\_image\_size](--dynamic_image_size.md)、[--dynamic\_dims](--dynamic_dims.md)参数同时使用，同时设置时模型转换报错。
- [--mode](--mode.md)取值为7时，不支持配置该参数。

## 参数取值

**参数值：**
输入节点的index与shape提示信息的组合，例如"0:[16,32,208,208];1:[16,3,224,224]"。

**参数值格式：**

- 单个输入的格式为`index:[n,c,h,w]`，其中index为输入节点的序号（从0开始计数），多个输入之间使用英文分号分隔。
- 指定的参数必须放在双引号中。

**参数值约束：**

- shape提示信息需要用英文中括号\[\]包括，各维度的取值为大于等于0的整数。
- shape提示信息的维度个数需要与对应输入的实际维度个数一致，否则该提示信息在编译期不生效。

**参数默认值：**
无。不设置时该功能不生效。

## 推荐配置及收益

无。

## 示例

```bash
atc --input_hint_shape="0:[16,32,208,208];1:[16,3,224,224]" ...
```
