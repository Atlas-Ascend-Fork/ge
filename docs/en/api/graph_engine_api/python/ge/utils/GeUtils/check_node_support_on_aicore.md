# check\_node\_support\_on\_aicore

<!-- md-trans-meta sourceCommit=6fb6490d618ca832d83f4b94003e6b4e14b4eaea translatedAt=2026-12-07T07:33:10.813Z pushedAt=2026-12-16T02:04:46.597Z nl=2 -->

## Applicable Products

Supported on all chips.

## Function Description

Validates the passed-in **Node** to check whether it supports execution on the **AI Core**.

## Prototype

```python
check_node_support_on_aicore(node: Node) -> Tuple[bool, str]
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| node | Input | Node to be checked, of the **Node** type. |

## Return Value

- \(Tuple\[bool, str\]\) returns a \(is\_supported, unsupported\_reason\) tuple.
- If **is\_supported** is set to **True**, the node supports execution on the AI Core. If it is set to **False**, the node cannot be executed on the AI Core.
- **unsupported\_reason** is the specific reason why the node is not supported.

## Constraints

- If the check operation fails, **RuntimeError** is thrown.
- Before calling this API, ensure that the shape of the node has been inferred, because the validation process requires shape information for judgment.
