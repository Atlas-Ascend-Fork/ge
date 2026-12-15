# 高级功能

本章节介绍ATC工具提供的高级功能，包括开启AIPP和单算子模型转换。

- 开启AIPP：AIPP（Artificial Intelligence Pre-Processing）人工智能预处理，用于在AI Core上完成数据预处理，包括改变图像尺寸、色域转换（转换图像格式）、减均值/乘系数（改变图像像素），数据预处理之后再进行真正的模型推理。关于AIPP的基本概念、开启方法以及AIPP配置文件的相关配置，请参见[开启AIPP](enable_aipp.md)。

- 单算子模型转换：将基于Ascend IR定义的单算子描述文件（\*.json）转换成适配AI处理器的离线模型（\*.om），用于验证单算子的功能，详细操作请参见[单算子模型转换](../singleop_model_convert/singleop_model_convert.md)。
