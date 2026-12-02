# Weak-Symbol Interface Cross-Version Compatibility Constraints

> Target audience: custom operator / tiling / custom pass developers (direct consumers of external header interfaces), and GE developers adding new external interfaces.
> Companion rules: coding red lines, GE framework rule 3 (external interface API/ABI compatibility, capability extension, consumer-side code injection control).

## 1. Mechanism Background

CANN components are released on independent cadences. The toolkit version used to compile an operator so and the runtime toolkit version of the deployment environment are not controlled (e.g., artifacts compiled with the 9.3.0 toolkit may be deployed with 8.5.0~9.2.0 runtimes). The **reference form** in the consumer so determines its loadability on old runtimes that do not provide the interface:

| Reference form | Behavior on old runtimes (interface not introduced) |
|---|---|
| Strong (U) | **The entire so fails dlopen** — all other operators/capabilities in the same so become unavailable (collateral damage) |
| Weak (w) | Resolves to nullptr; the consumer may skip the capability after a null check (degradation), and the so loads |

Newly added non-inlinable interfaces in external headers, after admission evaluation, are declared as weak symbols via dual-branch macros (e.g., `GE_CONTEXT_API_IMPORT`/`GE_GRAPH_API_IMPORT`): the framework side (with `GE_API_EXPORTS` defined) compiles them as strong definitions; the consumer side compiles them as `__attribute__((weak))`. Signatures/semantics/layout are unchanged; on new runtimes where the symbol exists, behavior is identical to a strong reference.

## 2. Identifying the Minimum Companion Runtime Version of an Interface

- The **minimum companion runtime version of an interface = its Doxygen `@since` annotation**;
- When the runtime version is lower than `@since`, the weak reference resolves to nullptr — this is the basis for null-check degradation.

## 3. Consumer Null-Check and Degradation Discipline (Core Obligation)

A weak-symbol interface must be null-checked before invocation; when null, skip the capability and **never dereference**. Two recommended forms:

(1) **Version gating preferred** (prefixed to a whole path): framework-driven paths such as TilingFunc/ExecuteFunc of a custom operator are only triggered after successful registration, and registration is version-gated — when the gate does not pass, the operator is not registered and the weak symbols are never invoked, which is inherently safe. Consumers should keep dependencies on new interfaces inside gated paths.

(2) **PMF null check** (per-interface granularity, for direct calls outside gating):

```cpp
if (&gert::EagerOpExecutionContext::RequestAttachedStream != nullptr) {
  auto stream = ctx->RequestAttachedStream(key, flags);
} else {
  // Runtime older than the interface @since: skip the capability (degrade), never dereference
}
```

Prohibited: dereferencing/calling after a failed null check; invoking weak-symbol interfaces in static initialization code **without a null check** (static initialization cannot recover via exceptions — a missed null check becomes a load-time crash. Using weak symbols during static initialization is permitted only when the weak reference is null-checked first and skipped on failure; the official `REG_OP_*` macros and the §5 example both follow this form: probe the weak reference, null-check, then call).

## 4. Non-Null-Checkable Scenarios and Limitations (Consumer Notes)

| Scenario | Limitation | Fallback |
|---|---|---|
| Constructors / destructors / assignment operators | No PMF in C++; address cannot be taken for a null check | Version gating (never construct such objects on old runtimes); framework-driven registration gating protects naturally |
| Chained calls (e.g., `builder.IrDefInputsV2({...}).IrDefAttrsV2({...})`) | No place to insert null checks in intermediate steps | Prefix the whole path with version gating |
| Deriving from a base class with virtual functions | vtable/typeinfo strong references are not protected by weak marks | Consumers split the so (derived classes and old-runtime-compatible capabilities in separate so's) |
| `.a` static-linkage form | Weak undefined references do not trigger archive member extraction (ld semantics: only strong U triggers) | Consumer defines `GE_API_EXPORTS` when compiling to restore strong references (escape hatch) |
| `-Bsymbolic` link option | Consumer-side local weak-definition fallback fails (interposition disabled) | Only the GE-side source weak declaration works |

## 5. Registration Mechanisms (Consumer-Side Code Injection) with Built-In Compatibility Encapsulation

The `REG_OP_*` family registration macros are the recommended path for operator integration. The macros already encapsulate weak-reference probing and version gating: when the version is insufficient, constructing the registration object is skipped and consumers need not handle it themselves; any modification to macro forms is subject to the regression constraints of the coding red line "consumer-side code injection control".

If a consumer bypasses the macros for special reasons and directly invokes the `CustomOpCreatorRegister` constructor to register on its own, the in-macro gating does not apply — **the gating obligation is theirs**: constructors have no PMF and cannot be null-checked, so a version probe must be prefixed — when the runtime is below the required version of the overload, skip the construction or fall back to a lower-version overload, and never dereference. The required runtime version of each overload is defined by the header `@since` annotation and the version release notes; the V2 registration framework itself was introduced in 9.0.0, and no constructor is resolvable on earlier runtimes.

Self-registration gating must follow the same pattern as the official macro (version probing uses the public ACL API `aclsysGetVersionNum` via a weak reference, null-checked before the call):

```cpp
#include <memory>
static char pkg_name[] = "ge-executor";  // the real signature takes char*; a string literal (const char[N]) cannot be passed, so use a writable buffer
static int probe_version(char *, int32_t *) __attribute__((weakref("aclsysGetVersionNum")));
static int32_t version_num = 0;
static const bool probe_ok = (probe_version != nullptr && probe_version(pkg_name, &version_num) == 0 &&
                                version_num >= 90200000);  // required version of the 5-param overload; the version release notes prevail
// The registration object must have static storage duration (registration relies on the constructor side effect; a block-scope object unregisters on destruction).
// Same form as the official REG_OP_* macros: the ternary is evaluated during static initialization and yields nullptr (no construction) when the version is insufficient
static const std::unique_ptr<ge::CustomOpCreatorRegister> g_reg =
    probe_ok ? std::unique_ptr<ge::CustomOpCreatorRegister>(
                 new ge::CustomOpCreatorRegister(op_type, backend, priority, engine, creator))
             : nullptr;
```

## 6. Provider Admission Constraint

Weak symbols are **NOT** a default requirement for new interfaces: a new interface may be weak-declared only after "layered admission evaluation" (interface review confirming: a cross-version usage scenario exists, the consumer cannot solve it on their own, and the call path is null-checkable/gateable) — coding red lines, GE framework rule 3, capability extension.
