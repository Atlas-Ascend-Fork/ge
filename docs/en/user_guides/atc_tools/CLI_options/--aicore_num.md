# --aicore\_num

<!-- md-trans-meta sourceCommit=7b946b110fe8b11161bb12dba91094b2b06ac959 translatedAt=2026-12-07T06:09:13.117Z pushedAt=2026-12-15T10:46:00.858Z nl=2 -->

## Applicable Products

Supported on all chips.

## Function Description

Used to configure the AI Core count used during model compilation.

## Parameter Values

**Parameter value:** "integer1|integer2" (separated by "|") or "integer1". The meaning of the parameter value depends only on the value form and the Cube:Vector core ratio of the AI processor itself. Integer 1 indicates the number of Cube Cores in the AI Core used during operator build. Integer 2 indicates the number of Vector Cores used during operator build.

- Value scenario 1 (paired syntax): In the "integer1|integer2" form, allocation is performed directly according to the configuration, with no derivation. integer1 and integer2 must satisfy a 1:1 or 1:2 relationship.

- Value scenario 2 (single value): "integer1" only configures the number of AI Cores. The number of Vector Cores is automatically derived by GE according to the Cube:Vector core ratio of the AI processor:
  - When the Cube:Vector ratio is 1:2, the number of Vector Cores = 2 × integer1.
  - When the Cube:Vector ratio is 1:1, the number of Vector Cores = integer1.

  "integer1" is equivalent to "integer1|" and "integer1|0", and all of them participate in the derivation described above.

The Cube:Vector core ratio of the AI processor can be viewed in the `${INSTALL_DIR}/<arch>-linux/data/platform_config/xxx.ini` file:

    ```ini
    [SoCInfo]
    # The parameter is configured as the default value, which is the maximum value
    ai_core_cnt=24
    cube_core_cnt=24
    vector_core_cnt=48
    ```
As shown above, the AI processor has a maximum of 24 Cube Cores and 48 Vector Cores, and the Cube:Vector core ratio is 1:2. According to value scenario 2, when "integer1" is configured as 12, 24 Vector Cores are derived. If `cube_core_cnt` is not configured, `ai_core_cnt` is used as the Cube Core quantity to calculate the ratio.

**Parameter value constraints:**

- When the value of [--mode](./--mode.md) is **7**, only core count control in static shape scenarios is supported.
- In the paired syntax, when the right side is configured as 0 (for example, "integer1|0") or left empty (for example, "integer1|"), it is equivalent to configuring only integer1, and the number of Vector Cores is derived according to the single-value syntax. Configuring only "0" (single value 0) is equivalent to not configuring this parameter, and no derivation is performed.
- The entire parameter value must be greater than or equal to 0 and less than or equal to the maximum value of the corresponding core count. The value range of the single-value syntax is 1 to the maximum number of Cube Cores (for products without independent Cube Cores, the maximum number of AI Cores). If the value is out of range or the format is invalid (for example, containing "+", leading zeros, spaces, decimals, non-numeric characters, or overflow), only a warning is printed during the parsing phase and no derivation is performed, and the parameter is reported as invalid (E10001) during the initialization phase.
- If the operator compilation cache function is enabled while this parameter is configured (the [--op\_compiler\_cache\_mode](--op_compiler_cache_mode.md) parameter is set to "enable" or "force"), this parameter takes effect only during the first compilation. If you want this parameter to take effect in non-first compilations, you need to clear the cache on the compilation disk.

Here, $\{INSTALL\_DIR\} must be replaced with the file storage path after CANN software installation. Taking installation by the root user as an example, the default file storage path after installation is /usr/local/Ascend/cann. <arch\> indicates the specific operating system architecture, and xxx must be selected based on the actual product.

## Recommended Configuration and Benefits

None.

## Example

- Scenario 1 configuration example:

    ```bash
    atc --aicore_num="24|48" ...
    ```

- Configuration example for scenario 2:

    ```bash
    atc --aicore_num="10|" ...
    or
    atc --aicore_num="10" ...
    ```

## Understanding the Relationship Among AI Core, Cube Core, and Vector Core

To help you understand the relationship among AI Core, Cube Core, and Vector Core, the definition of Core is clarified first. A Core is a compute core that has an independent Scalar compute unit. Typically, the Scalar compute unit is responsible for functions such as SIMD (Single Instruction Multiple Data) instruction issue of a compute core. Therefore, this Scalar compute unit is also commonly referred to as the scheduling unit within the core. The AI data processing core units differ across products and are currently classified into the following categories:

- When the AI data processing core unit is an AI Core:
  - Within an AI Core, Cube and Vector share one Scalar scheduling unit.

    <!-- npu="910" id8 -->
    Here, the Atlas training products are used as an example.
    <!-- end id8 -->

    ![Diagram](../figures/logical_architecture.png)

  - Within an AI Core, Cube and Vector each have their own Scalar scheduling unit, and are therefore referred to as Cube Core and Vector Core, respectively. In this case, one Cube Core and a group of Vector Cores are defined as one AI Core, and the number of AI Cores is usually calculated based on the number of Cube Cores.

    <!-- npu="910b" id9 -->
    Here, the Atlas A2 products are used as an example.
    <!-- end id9 -->

    ![Diagram](../figures/logical_architecture_0.png)

- When the AI data processing core units are an AI Core and a separate Vector Core: Both the AI Core and the Vector Core have independent Scalar scheduling units.

    <!-- npu="310p" id10 -->
    Here, the Atlas inference products are used as an example.
    <!-- end id10 -->

    ![Diagram](../figures/logical_architecture_1.png)

## Dependency Constraints

None.
