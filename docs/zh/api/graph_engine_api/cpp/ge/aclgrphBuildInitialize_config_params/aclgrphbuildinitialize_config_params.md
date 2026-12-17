# aclgrphBuildInitialize支持的配置参数

本章节介绍调用[aclgrphBuildInitialize](../aclgrphBuildInitialize.md)接口时，global_options全局配置参数支持的配置项。配置参数以map映射表形式传入，key为参数类型，value为参数值，均为字符串格式，用于描述离线模型编译初始化信息。若与[aclgrphBuildModel](../aclgrphBuildModel.md)接口传入的options中存在重复配置项，则以aclgrphBuildModel传入的为准。
