# Project Hierarchy Analysis

This repository is Envoy: a large Bazel-built C++ proxy with a strong separation between protobuf
APIs, public C++ interfaces, production implementations, extensions, tests, mobile bindings, docs,
packaging, and developer tooling.

## 1. Executive Hierarchy

The main hierarchy is layered rather than purely folder-oriented:

```text
Root metadata and build entry points
  |
  +-- api/                  Protobuf API and xDS schema contracts
  +-- envoy/                Public C++ interface headers
  +-- source/               Production C++ implementation
  |     +-- common/         Reusable core implementation
  |     +-- server/         Standalone server orchestration
  |     +-- exe/            Binary entry point and process glue
  |     +-- extensions/     Built-in extension implementations
  |
  +-- test/                 Unit, integration, fuzz, benchmark, mocks, and helpers
  +-- contrib/              Contrib extensions, mirroring source/extensions
  +-- mobile/               Envoy Mobile module and platform bindings
  +-- docs/                 User and API documentation
  +-- bazel/, ci/, tools/   Build, CI, repository, and developer automation
  +-- configs/              Example Envoy configurations
  +-- distribution/         Docker, Debian, and binary packaging
```

The dependency direction is generally:

```text
api/*.proto and envoy/*.h define contracts
  -> source/common implements reusable behavior
  -> source/server wires the standalone server
  -> source/exe builds the executable
  -> source/extensions adds pluggable behavior
  -> test mirrors and validates all of the above
```

The root `BUILD` file exposes the primary `envoy` target as an alias to `//source/exe:envoy`.
`MODULE.bazel` identifies the module as `envoy` at `1.37.0-dev` and wires local module overrides
for `api/`, `mobile/`, and `mobile/envoy_build_config/`.

## 2. Size And Distribution Snapshot

Local file inventory, excluding generated `bazel-*` symlink trees, shows about 13,828 tracked paths
visible to `rg --files`.

Largest top-level areas:

| Area | Approx. file count | Role |
| --- | ---: | --- |
| `test/` | 4,843 | Unit, integration, fuzz, benchmark, mocks, fixtures |
| `source/` | 3,524 | Main production implementation |
| `api/` | 1,242 | Protobuf API definitions and API tooling |
| `mobile/` | 1,017 | Envoy Mobile implementation, bindings, examples, tests |
| `docs/` | 767 | Public docs and documentation tooling |
| `contrib/` | 753 | Contrib extensions and executable targets |
| `compat/` | 359 | Compatibility support, notably OpenSSL compatibility |
| `tools/` | 301 | Repository automation and developer tools |
| `envoy/` | 300 | Public C++ interface headers |
| `changelogs/` | 264 | Release notes and change entries |
| `bazel/` | 177 | Bazel rules, external dependency metadata, toolchains |

Dominant file types:

| Type | Approx. count | Meaning |
| --- | ---: | --- |
| `.cc` | 3,917 | C++ implementation and tests |
| `.h` | 2,684 | C++ interfaces, declarations, mocks, helpers |
| `.proto` | 846 | API, config, service, and data-plane schemas |
| `.yaml` / `.yml` | 615 | Config examples, CI, dependency metadata |
| `.rst` | 514 | Documentation source |
| `.java`, `.kt`, `.swift` | 406 combined | Mobile platform bindings and examples |
| `.py`, `.sh`, `.bzl` | 389 combined | Tooling, CI, Bazel build logic |

## 3. Top-Level Directory Responsibilities

| Path | Responsibility | Change impact |
| --- | --- | --- |
| `api/` | Protobuf contracts for xDS, bootstrap, config, services, admin, data, and extension messages. | High compatibility impact. Changes may require docs, generated metadata, validation, and API review. |
| `envoy/` | Public C++ interfaces for core subsystems. Mostly abstract contracts. | High blast radius. Implementations and mocks usually need synchronized updates. |
| `source/` | Production implementation for the proxy binary, core runtime, server, and built-in extensions. | Main behavior surface. Risk depends on subsystem touched. |
| `test/` | Test tree that mirrors production code plus integration, fuzz, mocks, fixtures, and helpers. | Should evolve with `source/`, `envoy/`, and `api/` changes. |
| `contrib/` | Extensions outside the main core extension set. Layout mirrors `source/extensions/`. | Extension-specific, but still built and tested through Bazel paths. |
| `mobile/` | Envoy Mobile as a related module with platform bindings, examples, tests, and CI. | Mostly isolated from server binary, but shares API/build concepts. |
| `docs/` | User-facing docs, API docs support, release inventories, and documentation tooling. | Required for user-visible config or behavior changes. |
| `configs/` | Example Envoy configurations and templates. | Useful for demos and manual validation. |
| `bazel/` | Custom Bazel rules, dependency setup, toolchains, patches, and build helpers. | Broad build and CI impact. |
| `ci/` | CI scripts, matrix definitions, and Docker test/build helpers. | Affects repository automation and presubmit behavior. |
| `distribution/` | Docker, Debian, Docker Hub, and binary packaging assets. | Packaging and release impact. |
| `tools/` | Miscellaneous repository tooling, dependency tools, API tools, type tooling, linters. | Tool-specific, sometimes broad CI impact. |
| `support/` | Developer support scripts such as hooks. | Local developer workflow impact. |
| `security/` | Security templates and historical postmortems. | Process and disclosure documentation. |
| `restarter/` | Hot restart Python wrapper. | Operational runtime support. |
| `compat/` | Compatibility shims and third-party compatibility support. | Low-level dependency compatibility impact. |

## 4. Production Source Hierarchy

`source/` is the implementation center of the repository.

### `source/common/`

`source/common/` contains reusable core implementation code that is not tied exclusively to the
standalone Envoy server process. It implements many contracts declared under `envoy/`.

Important subsystems:

| Path | Responsibility |
| --- | --- |
| `source/common/http/` | HTTP codecs, connection manager support, header utilities, async client, HTTP/1, HTTP/2, HTTP/3, filter manager, request IDs, paths. |
| `source/common/network/` | Connections, listeners, sockets, DNS, addresses, lower-level I/O, transport support. |
| `source/common/upstream/` | Cluster manager, hosts, load balancing, health checks, priorities, endpoints, connection pools, outlier behavior. |
| `source/common/router/` | Route matching, retry/hedging, path rewriting, shadowing, upstream request behavior. |
| `source/common/config/` | xDS subscriptions, resource decoding, dynamic config providers, type mapping, config helpers. |
| `source/common/event/` | Dispatcher and event-loop implementation. |
| `source/common/stats/` | Stats store, scopes, symbol tables, histograms, metric helpers. |
| `source/common/tls/`, `source/common/ssl/`, `source/common/crypto/` | TLS, certificate, SSL, and crypto plumbing. |
| `source/common/quic/` | QUIC and HTTP/3 support. |
| `source/common/grpc/` | gRPC async clients, muxes, credentials, status handling. |
| `source/common/runtime/` | Runtime feature flags and runtime support. |
| `source/common/protobuf/`, `source/common/json/` | Protobuf and JSON support utilities. |
| `source/common/matcher/` | Generic matching infrastructure. |

This is usually the first area to inspect for core data path behavior.

### `source/server/`

`source/server/` wires the reusable core into a standalone Envoy server. It owns server startup,
bootstrap loading, workers, listener management, hot restart integration, admin endpoints, overload,
and server-wide factory contexts.

Representative areas:

| Path or file | Responsibility |
| --- | --- |
| `source/server/instance_impl.*` | Main server instance implementation. |
| `source/server/options_impl.*` | Command-line and process options. |
| `source/server/configuration_impl.*` | Server configuration construction and validation. |
| `source/server/factory_context_impl.*` | Factory context passed to extensions. |
| `source/server/admin/` | Admin listener and handlers for stats, config dump, clusters, listeners, runtime, logs, profiling. |
| `source/server/hot_restart*` | Hot restart parent/child plumbing. |
| `source/server/config_validation/` | Config-validation-mode support. |

### `source/exe/`

`source/exe/` contains the final binary entry point and process-wide startup glue.

Key files:

| Path | Responsibility |
| --- | --- |
| `source/exe/main.cc` | Main executable entry point. |
| `source/exe/main_common.*` | Shared startup and command dispatch logic. |
| `source/exe/process_wide.*` | Process-wide initialization. |
| `source/exe/platform_impl.*` | Platform-specific process implementation. |
| `source/exe/stripped_main_base.*` | Stripped/static binary variant support. |

## 5. Extension Hierarchy

`source/extensions/` is the largest production implementation area. It contains built-in extension
implementations grouped by extension type. Extension config messages typically live under
`api/envoy/extensions/...`, and tests usually live under `test/extensions/...`.

At this snapshot, `source/extensions/extensions_build_config.bzl` contains about 318 registered
extension name entries. `source/extensions/all_extensions.bzl` combines required extensions,
configurable extensions, core extension helpers, and filter selection helpers.

Major extension families:

| Path | Responsibility |
| --- | --- |
| `source/extensions/filters/http/` | HTTP filters. Largest filter family. |
| `source/extensions/filters/network/` | L4/network filters, including HTTP connection manager and TCP proxy style filters. |
| `source/extensions/filters/listener/` | Listener filters such as inspectors and original destination/source behavior. |
| `source/extensions/filters/udp/` | UDP filters such as DNS and UDP proxy behavior. |
| `source/extensions/clusters/` | Cluster implementations and cluster plugins. |
| `source/extensions/transport_sockets/` | TLS, raw buffer, QUIC, proxy protocol, tap, and related transport sockets. |
| `source/extensions/load_balancing_policies/` | Load balancing policy extensions. |
| `source/extensions/access_loggers/` | Access log sink implementations. |
| `source/extensions/stat_sinks/` | Stats sink implementations. |
| `source/extensions/tracers/` | Distributed tracing integrations. |
| `source/extensions/common/` | Shared extension helper code. |
| `source/extensions/matching/` | Matching inputs, actions, and matcher extensions. |
| `source/extensions/http/` | HTTP-adjacent extension points outside the filter chain, such as cache, header validators, original IP detection. |
| `source/extensions/quic/` | QUIC-specific extensions. |
| `source/extensions/resource_monitors/` | Resource monitors for overload management. |
| `source/extensions/wasm_runtime/` | WASM runtime integrations. |

Filter implementation volume under `source/extensions/filters/` is concentrated in:

| Filter family | Approx. file count |
| --- | ---: |
| HTTP filters | 530 |
| Network filters | 326 |
| UDP filters | 47 |
| Listener filters | 42 |

Extension organization rules:

- Each extension should live in its own directory and namespace.
- Common helper code should sit in the closest appropriate `common/` directory.
- Removable extensions are registered in `source/extensions/extensions_build_config.bzl`.
- Required/core extension selection is handled by `source/extensions/all_extensions.bzl`.
- Contrib extensions follow a parallel structure under `contrib/`.

## 6. API Schema Hierarchy

`api/` is the protobuf contract layer. It defines configuration, xDS, service, admin, data-plane,
shared type, and extension schemas.

Important areas:

| Path | Responsibility |
| --- | --- |
| `api/envoy/config/` | Core config messages: bootstrap, clusters, listeners, routes, endpoints, access logs, health checks, metrics, overload, RBAC, tracing, transport sockets, upstream config. |
| `api/envoy/extensions/` | Extension-specific config schemas. Mirrors many `source/extensions/` areas. |
| `api/envoy/service/` | xDS and service APIs: discovery, LDS, RDS, CDS, EDS, SDS, ALS, tap, metrics, runtime, status, ext_authz, ext_proc, rate limit, load stats. |
| `api/envoy/admin/` | Admin API messages. |
| `api/envoy/data/` | Data-plane runtime messages. |
| `api/envoy/type/` | Shared type definitions. |
| `api/envoy/annotations/` | API annotations and validation metadata. |
| `api/contrib/` | Protobuf config for contrib extensions. |
| `api/test/`, `api/tools/`, `api/versioning/` | API tests, tooling, and versioning support. |

Typical user-visible feature flow:

```text
api/envoy/.../*.proto
  -> generated API/build metadata
  -> source/common or source/extensions implementation
  -> test/common, test/extensions, or test/integration coverage
  -> docs/ updates when behavior or config is user-facing
```

## 7. Public Interface Hierarchy

`envoy/` contains public C++ interface headers. These are contracts consumed by core implementation,
extensions, server code, and tests.

Representative interface groups:

| Path | Responsibility |
| --- | --- |
| `envoy/http/` | HTTP codec, filters, async client, header maps, connection pools, routing-facing HTTP contracts. |
| `envoy/network/` | Connections, listeners, sockets, DNS, transport sockets, network filters. |
| `envoy/upstream/` | Cluster manager, hosts, load balancers, connection pools, health checking, priority sets. |
| `envoy/router/` | Router-facing contracts for matching, route behavior, internal redirects, cluster specifiers. |
| `envoy/config/` | Dynamic config, xDS managers, subscriptions, typed config, validators, extension config providers. |
| `envoy/server/` | Server instance, admin, lifecycle, options, overload, watchdog, factory context interfaces. |
| `envoy/event/` | Dispatcher, timers, file events, deferred deletion, signals. |
| `envoy/stats/` | Metrics interfaces and stats abstractions. |
| `envoy/runtime/` | Runtime feature flag interfaces. |
| `envoy/ssl/` | TLS/SSL interfaces. |
| `envoy/grpc/` | gRPC client abstractions. |
| `envoy/registry/` | Extension registration contracts. |

Changes under `envoy/` are usually cross-cutting. They often require:

- Implementation updates under `source/`.
- Mock updates under `test/mocks/`.
- Unit test updates in the mirrored test directory.
- Integration or extension updates when the interface is broadly consumed.

## 8. Test Hierarchy

`test/` mirrors production code heavily. That mirroring is the main navigation rule.

| Path | Mirrors or validates |
| --- | --- |
| `test/common/` | `source/common/` core implementation unit tests and fuzz corpora. |
| `test/server/` | `source/server/` server startup, config, hot restart, admin, and validation behavior. |
| `test/exe/` | `source/exe/` executable startup behavior. |
| `test/extensions/` | `source/extensions/` extension unit tests and fixtures. |
| `test/integration/` | End-to-end tests using real Envoy server code, fake downstreams, and fake upstreams. |
| `test/mocks/` | Mock implementations of public interfaces from `envoy/`. |
| `test/fuzz/` | Fuzz harness support. |
| `test/config_test/`, `test/config/` | Config loading and validation tests. |
| `test/benchmark/` | Performance benchmarks. |

Large test areas:

| Area | Approx. file count | Meaning |
| --- | ---: | --- |
| `test/extensions/` | 2,091 | Extension tests and fixtures. |
| `test/common/` | 1,721 | Core implementation tests and corpora. |
| `test/integration/` | 307 | End-to-end server/data path tests. |
| `test/server/` | 210 | Standalone server tests. |

When adding or changing code, the closest mirrored test path is usually the right first stop.

## 9. Contrib Hierarchy

`contrib/` contains contrib extensions and contrib-specific executable targets. It intentionally
mirrors the main extension structure.

Notable families include:

- `contrib/*/filters/...` for contrib filters.
- `contrib/*/stat_sinks/...` for contrib stats sinks.
- `contrib/*/private_key_providers/...` for contrib private key providers.
- `contrib/exe/` for the contrib executable that includes contrib extensions.

Use `contrib/` for extensions governed by contrib policy rather than the default core extension
set.

## 10. Mobile Hierarchy

`mobile/` is a related module for Envoy Mobile. It has its own `MODULE.bazel`, Bazel workspace
support, CI scripts, platform code, examples, and tests.

`mobile/envoy_build_config/` supplies build configuration and extension registry support used by
mobile builds. The root `MODULE.bazel` uses a local path override for this module.

The mobile tree has a mixed language profile: C++, Java, Kotlin, Swift, Objective-C/Objective-C++,
Go tooling, Python scripts, and Bazel metadata.

## 11. Build And Ownership Hierarchy

Important build and ownership files:

| Path | Role |
| --- | --- |
| `BUILD` | Root Bazel aliases, exported metadata files, and package groups. |
| `MODULE.bazel` | Bzlmod module definition and local module overrides. |
| `WORKSPACE`, `WORKSPACE.bzlmod` | Workspace compatibility entry points. |
| `.bazelrc`, `.bazelversion` | Bazel configuration and versioning. |
| `bazel/` | Custom rules, external dependency metadata, patches, platforms, RBE/toolchains, wasm setup. |
| `source/extensions/extensions_build_config.bzl` | Main extension registry map. |
| `source/extensions/all_extensions.bzl` | Required/core extension selection helpers. |
| `CODEOWNERS`, `OWNERS.md`, `reviewers.yaml` | Review and ownership routing. |
| `DEPENDENCY_POLICY.md`, `EXTENSION_POLICY.md` | Project policy for dependencies and extensions. |

Root Bazel package groups separate extension config visibility, extension libraries, contrib
libraries, and mobile libraries. This is a structural guardrail that helps prevent core code from
accidentally depending on removable extensions.

## 12. Practical Navigation Paths

For a core HTTP behavior change:

```text
envoy/http/ or envoy/router/
  -> source/common/http/ or source/common/router/
  -> test/common/http/ or test/common/router/
  -> test/integration/ if behavior crosses real downstream/upstream paths
```

For a network/listener behavior change:

```text
envoy/network/
  -> source/common/network/ or source/extensions/filters/network/
  -> test/common/network/ or test/extensions/filters/network/
  -> test/integration/ for real socket/listener scenarios
```

For a new or changed extension:

```text
api/envoy/extensions/...        optional or required config schema
source/extensions/...           implementation and factory
source/extensions/extensions_build_config.bzl
test/extensions/...             unit tests and fixtures
docs/                           user-facing docs when config or behavior is exposed
CODEOWNERS                      ownership update if needed
```

For a server startup or admin change:

```text
source/exe/main_common.*
  -> source/server/instance_impl.*
  -> source/server/configuration_impl.*
  -> source/server/admin/
  -> test/exe/, test/server/, or test/integration/
```

For an API change:

```text
api/envoy/.../*.proto
  -> API validation/versioning tooling
  -> generated code consumers under source/
  -> config tests and extension/core tests
  -> docs/ if user-facing
```

For a build/dependency change:

```text
MODULE.bazel, WORKSPACE*, .bazelrc
  -> bazel/
  -> dependency policy/tooling under tools/dependency/
  -> CI matrix under ci/ and .bazelci/
```

## 13. Change Impact Matrix

| Change location | Typical blast radius | Tests to consider |
| --- | --- | --- |
| `api/envoy/...` | API compatibility, generated docs, config parsing, xDS clients/servers. | API validation, config tests, extension/core tests, docs checks. |
| `envoy/...` | Interface consumers across source, extensions, mocks, and tests. | Unit tests for implementations, mock compilation, integration tests if behavior changed. |
| `source/common/http`, `network`, `router`, `upstream` | Core data path behavior and performance. | Unit tests, fuzz tests, integration tests, targeted benchmarks if hot path. |
| `source/server`, `source/exe` | Process startup, config validation, admin, lifecycle, hot restart. | `test/server`, `test/exe`, config validation tests, integration tests. |
| `source/extensions/...` | Extension-specific behavior and extension registry/build composition. | Mirrored `test/extensions/...`, targeted integration tests for data path extensions. |
| `source/extensions/extensions_build_config.bzl` | Which extensions compile into builds. | Build target validation and extension-specific tests. |
| `bazel/`, `MODULE.bazel`, `.bazelrc` | Broad build, dependency, toolchain, and CI behavior. | Presubmit/build matrix, affected target builds. |
| `mobile/` | Mobile SDK behavior and platform bindings. | Mobile-specific Bazel targets and platform tests. |
| `docs/`, `configs/` | User-facing examples and documentation. | Docs build, config validation where examples are executable. |

## 14. Mental Model

Think of the repository as five primary rings:

1. `api/` defines wire/config contracts.
2. `envoy/` defines C++ contracts.
3. `source/common/`, `source/server/`, and `source/exe/` implement the core proxy and binary.
4. `source/extensions/` and `contrib/` plug behavior into the core through registries and factories.
5. `test/`, `docs/`, `configs/`, `bazel/`, `ci/`, `tools/`, `distribution/`, and `mobile/` validate,
   document, build, package, and adapt the core for different environments.

The most reliable way to navigate is to follow the mirror:

```text
api schema -> public interface -> source implementation -> extension registration -> mirrored test -> docs/config
```

