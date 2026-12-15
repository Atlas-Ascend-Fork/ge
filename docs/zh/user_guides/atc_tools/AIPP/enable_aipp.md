# 开启AIPP

AIPP功能在模型转换阶段开启，通过在ATC命令中加入[--insert\_op\_conf](../CLI_options/--insert_op_conf.md)参数插入AIPP预处理算子，在推理之前即可完成色域转换、改变图像尺寸、减均值/乘系数等数据预处理。本章节介绍AIPP的基本概念、开启方法以及AIPP配置文件的相关配置。
