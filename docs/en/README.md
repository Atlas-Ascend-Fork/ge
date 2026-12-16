# GE Documentation Overview

## Documentation

- [Graph Development Guide](../en/user_guides/graph_dev/README.md)

  Designed for single-card graph compilation and execution, providing GE basic concepts, principles, and how to use GE graph engine interfaces for graph construction, compilation and execution.

- [DataFlow Development Guide](../en/user_guides/dflow/index.md)

  Designed for heterogeneous and cluster graph compilation and execution, introducing how to build, modify, compile and execute computation graphs through DataFlow interfaces.

- [LLM DataDist Development Guide](../en/user_guides/llm_datadist/index.md)

  Designed for large models, introducing how to use LLM-DataDist interfaces to implement data transmission between clusters and build large model inference disaggregated frameworks.

## Technical Articles

- [Computation Graph Optimization](https://www.hiascend.com/zh/developer/techArticles/20240621-1)

    Introduces how GE improves algorithm computation efficiency through general graph optimization techniques (such as constant folding) and unique enhanced graph optimization techniques (such as Shape optimization).

- [Multi-Stream Parallelism](https://www.hiascend.com/zh/developer/techArticles/20240701-1)

    Introduces the implementation principles and enabling methods of multi-stream parallelism technology, and how to improve hardware resource utilization through this technology.

- [Memory Reuse](https://www.hiascend.com/zh/developer/techArticles/202407005-1)

    Introduces how GE combines industry-standard memory optimization methods, utilizes full-graph perspective to finely tune memory reuse algorithms and topological sorting, further compressing network memory occupation.

- [Model Sinking](https://www.hiascend.com/zh/developer/techArticles/20240715-1)

    Introduces how GE improves model scheduling performance and shortens model E2E execution time through graph mode Host scheduling and model sinking scheduling methods.

- [Dynamic Shape Graph Scheduling Acceleration](https://www.hiascend.com/zh/developer/techArticles/20250911-1)

    Introduces key technologies for Host scheduling optimization and how to improve heterogeneous system resource utilization through these technologies.

- [Automatic Fusion](../en/user_guides/graph_dev/autofuse/README.md)

    Introduces the implementation principles and enabling methods of automatic fusion, and how to shorten model E2E time through this technology.

## **API**

- GraphEngine API
- DataFlow API
  - [C++ Interface](../en/user_guides/dflow/dflow_api/README_cpp.md)
  - [Python Interface](../en/user_guides/dflow/dflow_api/README_python.md)
- LLM DataDist API
  - [C++ Interface](../en/user_guides/llm_datadist/llm_datadist_api/README_cpp.md)
  - [Python Interface](../en/user_guides/llm_datadist/llm_datadist_api/README_python.md)

## Architecture and Development Guide

- [Architecture Documentation](./design/README.md)

  Introduces GE architecture design from different dimensions, including module architecture, feature design documents and constraint & specification documents, helping developers quickly understand the overall project structure and core design decisions.

- [Development Guide](./contributions/precommit_guide.md)

  Records key design principles, constraint summary and coding red lines during the development process, guiding code writing and review.

## Precautions

The Chinese versions are authoritative for the documents in the following product documentation directory. A professional team translates and reviews the English versions before release. Because of translation and release cycles, the English versions may lag behind the Chinese versions. If the Chinese and English versions differ, use the Chinese versions.

- [docs/zh/api](../zh/api/)
- [docs/zh/user_guides/atc_tools](../zh/user_guides/atc_tools/)
- [docs/zh/user_guides/dflow](../zh/user_guides/dflow/)
- [docs/zh/user_guides/env_vars](../zh/user_guides/env_vars/)
- [docs/zh/user_guides/error_codes](../zh/user_guides/error_codes/)
- [docs/zh/user_guides/graph_dev](../zh/user_guides/graph_dev/)
- [docs/zh/user_guides/llm_datadist](../zh/user_guides/llm_datadist/)
- [docs/en/api（translate from docs/zh/api）](./api/)
- [docs/en/user_guides/atc_tools（translate from docs/zh/user_guides/atc_tools）](./user_guides/atc_tools/)
- [docs/en/user_guides/dflow（translate from docs/zh/user_guides/dflow）](./user_guides/dflow/)
- [docs/en/user_guides/env_vars（translate from docs/zh/user_guides/env_vars）](./user_guides/env_vars/)
- [docs/en/user_guides/error_codes（translate from docs/zh/user_guides/error_codes）](./user_guides/error_codes/)
- [docs/en/user_guides/graph_dev（translate from docs/zh/user_guides/graph_dev）](./user_guides/graph_dev/)
- [docs/en/user_guides/llm_datadist（translate from docs/zh/user_guides/llm_datadist）](./user_guides/llm_datadist/)
