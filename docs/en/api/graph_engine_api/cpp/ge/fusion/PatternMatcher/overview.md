# Overview

<!-- md-trans-meta sourceCommit=6fb6490d618ca832d83f4b94003e6b4e14b4eaea translatedAt=2026-12-07T07:03:07.165Z pushedAt=2026-12-16T02:04:46.534Z nl=2 -->

A utility class for subgraph matching. It receives a pattern definition and a graph to be matched, matches the graph against the pattern, and provides the **MatchNext** API to return matching results one by one.

## Header File to Include

```c++
#include <ge/fusion/pattern_matcher.h>
```

## Public Member Functions

```c++
explicit PatternMatcher(std::unique_ptr<Pattern> pattern, const GraphPtr &target_graph)
[[nodiscard]] std::unique_ptr<MatchResult> MatchNext()
```
