# PatternMatcherConfig Constructor and Destructor

<!-- md-trans-meta sourceCommit=6fb6490d618ca832d83f4b94003e6b4e14b4eaea translatedAt=2026-12-07T07:03:35.726Z pushedAt=2026-12-16T02:04:46.535Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <ge/fusion/pattern\_matcher\_config.h\>
- Library file: libge\_compiler.so

## Function Description

Constructor of **PatternMatcherConfig**.

## Prototype

```c++
PatternMatcherConfig()
```

## Parameters

None

## Return Value

None

## Constraints

For an object created through this constructor, all its member functions are disabled by default. Please use [PatternMatcherConfigBuilder](../PatternMatcherConfigBuilder/PatternMatcherConfigBuilder.md) to construct it.
