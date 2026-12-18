# BuildAndReset

<!-- md-trans-meta sourceCommit=6fb6490d618ca832d83f4b94003e6b4e14b4eaea translatedAt=2026-12-07T06:59:09.903Z pushedAt=2026-12-16T02:04:46.524Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <ge/es\_graph\_builder.h\>
- Library file: libeager\_style\_graph\_builder\_base.so, libeager\_style\_graph\_builder\_base\_static.a

## Function Description

Builds a computation graph.

## Prototype

- Builds a computation graph.

    ```c++
    std::unique_ptr<Graph> BuildAndReset() const
    ```

- Build the computation graph based on the output tensor list

    ```c++
    std::unique_ptr<Graph> BuildAndReset(const std::vector<EsTensorHolder> &outputs)
    ```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| outputs | Input | Vector of output tensor holders. |

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | std::unique_ptr\<Graph> | Returns the smart pointer to the built graph, or **nullptr** on failure. After the call, the graph builder is no longer available. |

## Constraints

When the graph builder is created with the execution graph category (the `kind` parameter is `C_GRAPH_EXECUTE` when constructing [EsGraphBuilder](EsGraphBuilder_constructor.md)), this API builds and returns a Graph object of the execution graph category, which is consistent with the builder category. Computation graph normalization is not performed for the execution graph category.

## Examples

- Build the computation graph.

    ```c++
    // 1. Create the graph builder (EsGraphBuilder).
    EsGraphBuilder builder("graph_name");
    // 2. Add two input nodes.
    EsTensorHolder [data0, data1] = builder.CreateInputs<2>();
    // 3. Add intermediate nodes. In C++, common operators such as addition, subtraction, multiplication, and division are overloaded and can be used directly.
    EsTensorHolder add = data0 + data1;
    // 4. Set the graph output.
    builder.SetOutput(add, 0);
    // 5. Complete the graph construction and obtain the constructed `Graph` object. Resources in `builder` are destroyed upon destruction.
    std::unique_ptr<ge::Graph> graph = builder.BuildAndReset();
    ```

- Build the computation graph based on the output tensor list.

    ```
    // 1. Create a graph builder (EsGraphBuilder).
    EsGraphBuilder builder("graph_name");
    // 2. Add two input nodes.
    EsTensorHolder [data0, data1] = builder.CreateInputs<2>();
    // 3. Add intermediate nodes. In C++, common operators such as addition, subtraction, multiplication, and division are overloaded and can be used directly.
    // 4. Set the graph output.
    // 5. Complete the graph construction and obtain the constructed `Graph` object. Resources in `builder` are destroyed upon destruction.
    std::unique_ptr<ge::Graph> graph = builder.BuildAndReset({data0 + data1}); // Complete steps 3, 4, and 5 in one line.
    ```
