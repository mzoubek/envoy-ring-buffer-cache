# Envoy Code Structure Summary

This document is a practical orientation guide for the Envoy repository. It focuses on the
directories and relationships that matter when reading code, changing behavior, adding extensions,
or finding tests.

Envoy is primarily a C++ project built with Bazel. The repository is organized around a few strong
boundaries:

- `api/` defines the protobuf API and xDS/configuration contract.
- `envoy/` defines public C++ interfaces between major subsystems.
- `source/` implements the proxy, server, executable, and built-in extensions.
- `test/` mirrors `source/` and `envoy/` with unit, integration, fuzz, benchmark, mock, and helper
  code.
- `bazel/`, `tools/`, `ci/`, `distribution/`, and `docs/` provide build, developer, release,
  packaging, and documentation support.

The top-level `BUILD` file exposes `//:envoy` as an alias to `//source/exe:envoy`, so the main
binary is assembled from the executable layer, server layer, common implementation layer, and the
selected extension set.

## 1. Top-Level Map

The important top-level directories are:

- `api/`: Protobuf definitions for Envoy's configuration APIs, xDS APIs, extension config messages,
  admin messages, data-plane data types, and service APIs.
- `envoy/`: Public C++ interface headers. These are mostly abstract classes used by core
  implementation code, extensions, and tests.
- `source/`: Production implementation code. This includes reusable core code, server-specific code,
  executable entry points, and built-in extensions.
- `test/`: Tests and test support. Most directories mirror `source/` and `envoy/`.
- `source/extensions/`: Built-in extension implementations.
- `contrib/`: Contrib extensions and a contrib executable target. Its layout largely mirrors
  `source/extensions/`.
- `mobile/`: Envoy Mobile code, platform bindings, examples, tests, CI support, and mobile-specific
  build configuration.
- `bazel/`: Envoy-specific Bazel rules, repository/dependency metadata, toolchain setup, platform
  definitions, patches, and build/test wrappers.
- `tools/`: Repository tooling for APIs, formatting, dependency management, release support, config
  checks, extension metadata, and developer workflows.
- `docs/`: Public documentation source and documentation-generation tooling.
- `configs/`: Example Envoy configurations.
- `ci/`: CI scripts and container build/test support.
- `distribution/`: Docker, Debian, binary, and Docker Hub distribution assets.
- `restarter/`: Python hot-restart wrapper.
- `security/`: Security process templates and historical security material.
- `support/`: Developer support scripts such as local hooks.

Root files such as `VERSION.txt`, `API_VERSION.txt`, `DEVELOPER.md`, `STYLE.md`,
`EXTENSION_POLICY.md`, `DEPENDENCY_POLICY.md`, `REPO_LAYOUT.md`, `MODULE.bazel`, `WORKSPACE`, and
`.bazelrc` define project metadata, contributor rules, build entry points, and local build behavior.

## 2. Layered Mental Model

The repository is easiest to navigate as a set of layers:

1. `api/` defines external API contracts using protobuf.
2. `envoy/` defines internal C++ subsystem contracts.
3. `source/common/` implements reusable proxy machinery.
4. `source/server/` wires that machinery into a standalone Envoy server.
5. `source/exe/` turns the server into the binary target.
6. `source/extensions/` adds configurable behavior for filters, clusters, transport sockets, access
   logs, tracing, stats, matching, health checks, retry, compression, and other extension points.
7. `test/` validates the layers with mirrored unit tests, integration tests, mocks, fuzz tests, and
   benchmarks.
8. `bazel/` and `tools/` control how the graph is built, generated, tested, checked, packaged, and
   released.

The boundaries are not perfect, but this model matches how most code is organized. For a feature,
start at its protobuf config in `api/`, follow the corresponding interface in `envoy/` if there is
one, inspect the implementation under `source/`, and then look for mirrored tests under `test/`.

## 3. Public Interfaces: `envoy/`

`envoy/` is the public C++ interface layer for core Envoy subsystems. Headers here define contracts
that implementation code, extensions, and tests depend on. A change in this tree usually has wider
blast radius than a local implementation change because it can affect mocks, extensions, and many
call sites.

Key areas include:

- `envoy/http/`: HTTP filters, codecs, connection pools, async clients, header maps, stream
  callbacks, protocol abstractions, request IDs, and HTTP-facing interfaces.
- `envoy/network/`: Connections, listeners, sockets, DNS, resolvers, transport sockets, socket
  interfaces, and network filters.
- `envoy/upstream/`: Cluster manager, clusters, hosts, priorities, health checking, load balancing,
  connection pools, and upstream transport concepts.
- `envoy/router/`: Router-facing contracts, route callbacks, cluster specifier plugins, path
  matching, and internal redirect behavior.
- `envoy/config/`: xDS subscriptions, config providers, typed config, validators, extension config
  providers, and configuration manager interfaces.
- `envoy/server/`: Server instance, admin, factory context, options, lifecycle, overload, watchdog,
  and process/server integration contracts.
- `envoy/event/`: Dispatchers, timers, file events, signal events, and deferred deletion.
- `envoy/stats/`, `envoy/runtime/`, `envoy/ssl/`, `envoy/grpc/`, `envoy/registry/`: Interfaces for
  metrics, runtime feature flags, TLS/SSL, gRPC clients, and extension registration.

If a public interface changes, check matching mocks under `test/mocks/` and implementations under
`source/common/`, `source/server/`, or `source/extensions/`.

## 4. Production Code: `source/`

`source/` is the production implementation tree. Its main subdirectories are:

- `source/common/`: Reusable core implementation code that is not specific to the standalone server
  binary.
- `source/server/`: Server implementation, bootstrap wiring, workers, listeners, admin, hot restart,
  lifecycle, overload handling, and config validation mode.
- `source/exe/`: Binary entry point and process-wide startup glue.
- `source/extensions/`: Built-in extensions.
- `source/docs/`: Developer/design documentation that is not part of public user docs.

### `source/common/`

`source/common/` implements much of the reusable proxy machinery behind the interfaces in `envoy/`.
It is the first place to inspect for core data-path behavior.

Important areas:

- `source/common/http/`: HTTP codecs, filter manager behavior, connection manager support, header
  utilities, async client code, connection pools, HTTP/1, HTTP/2, HTTP/3, request IDs, path helpers,
  and protocol utilities.
- `source/common/network/`: Connections, sockets, listeners, DNS/resolution helpers, connection
  balancing, address handling, transport plumbing, and low-level I/O behavior.
- `source/common/upstream/`: Cluster manager, cluster implementations, hosts, priorities, load
  balancing, health checks, endpoint metadata, upstream connection pools, and outlier-related
  behavior.
- `source/common/router/`: Route matching, route configuration, retry/hedging, shadowing, path
  rewriting, upstream request handling, scoped RDS, and router utilities.
- `source/common/config/`: xDS subscriptions, resource decoding, dynamic resources, config
  providers, watched directories, and configuration utility logic.
- `source/common/event/`: Dispatcher and event-loop implementation details.
- `source/common/stats/`: Stats stores, scopes, symbol tables, histograms, metric utilities, and
  thread-local stats handling.
- `source/common/ssl/`, `source/common/tls/`, `source/common/crypto/`: TLS, certificate, private key,
  and crypto plumbing.
- `source/common/grpc/`: gRPC async clients, muxes, credentials, status handling, and Google gRPC
  integration.
- `source/common/runtime/`, `source/common/protobuf/`, `source/common/json/`,
  `source/common/matcher/`: Runtime flags, protobuf helpers, JSON support, and generic matching.

Core HTTP/router/upstream changes usually involve `source/common/http`, `source/common/router`, or
`source/common/upstream`, with tests under the matching `test/common/...` path.

### `source/server/`

`source/server/` contains the standalone server implementation. It assembles bootstrap
configuration, workers, listeners, admin endpoints, hot restart, drain behavior, overload handling,
and server-wide factory contexts.

Notable areas:

- `source/server/instance_impl.*`: Main server instance implementation.
- `source/server/options_impl.*`: Command-line and process option parsing.
- `source/server/configuration_impl.*`: Server configuration construction and validation.
- `source/server/factory_context_impl.*` and `generic_factory_context.*`: Factory contexts passed
  into extensions and other factories.
- `source/server/admin/`: Admin listener and handlers for stats, config dumps, clusters, listeners,
  logs, runtime, profiling, and rendered output.
- `source/server/hot_restart*`: Hot restart parent/child and platform support.
- `source/server/config_validation/`: Alternate server pieces used when Envoy runs in config
  validation mode.

Changes here often need tests in `test/server/`, `test/exe/`, or `test/integration/`, depending on
whether the behavior is local, startup-related, or visible through a running Envoy.

### `source/exe/`

`source/exe/` contains the binary entry point and process-wide startup code.

Important pieces:

- `source/exe/main.cc`: Main executable entry point.
- `source/exe/main_common.*`: Shared startup and command dispatch logic.
- `source/exe/process_wide.*`: Process-wide initialization.
- `source/exe/platform_impl.*`: Platform-specific process support.
- `source/exe/posix/`, `source/exe/linux/`, `source/exe/win32/`: Platform-specific implementation
  directories.

The `source/exe/BUILD` file builds `envoy-static`, links `main_common`, and pulls in the selected
extension libraries through `source/extensions/all_extensions.bzl`.

## 5. Protobuf APIs: `api/`

`api/` contains the protobuf schema layer used to configure Envoy and communicate over xDS and
related services. These APIs are central to compatibility and are often the user-facing starting
point for a feature.

Important areas:

- `api/envoy/config/...`: Bootstrap, clusters, listeners, routes, endpoints, transport sockets,
  access logs, RBAC, metrics, tracing, overload, retry, health checking, and other core config
  messages.
- `api/envoy/extensions/...`: Extension-specific configuration messages. These usually correspond
  to implementation directories under `source/extensions/...`.
- `api/envoy/service/...`: xDS and service APIs, including discovery, cluster/endpoint/listener/route
  discovery, secret discovery, access logs, metrics, health, ext_authz, ext_proc, tap, load stats,
  runtime, status, and rate-limit services.
- `api/envoy/admin/...`: Admin API messages.
- `api/envoy/data/...`: Runtime and data-plane data messages.
- `api/envoy/type/...`: Shared type definitions.
- `api/envoy/annotations/...`: API annotations and validation metadata.
- `api/contrib/...`: Protobuf configuration for contrib extensions.
- `api/test/...`, `api/tools/...`, and `api/versioning/`: API tests, API tooling, and versioning
  support.

For configurable behavior, the common path is: define or update protobufs in `api/`, implement
config parsing/factory wiring in `source/`, add tests under the mirrored `test/` path, and update
documentation under `docs/` when the API is user-facing.

## 6. Extensions

Envoy's extension system is one of the main organizing patterns in the repository. Built-in
extensions live under `source/extensions/`, contrib extensions live under `contrib/`, and their
configuration APIs usually live under `api/envoy/extensions/...` or `api/contrib/...`.

Built-in extension families include:

- `source/extensions/filters/http/`: HTTP filters such as router, RBAC, JWT authn, ext_authz,
  ext_proc, Lua, gRPC JSON transcoding, rate limiting, compression, cache, OAuth2, fault injection,
  health check, header mutation, tap, WASM, and others.
- `source/extensions/filters/network/`: Network filters such as HTTP connection manager, TCP proxy,
  Redis proxy, Mongo proxy, RBAC, ext_authz, rate limit, SNI filters, Thrift, Dubbo, generic proxy,
  dynamic modules, and WASM.
- `source/extensions/filters/listener/`: Listener filters such as TLS inspector, HTTP inspector,
  original destination/source, proxy protocol, local rate limiting, and dynamic modules.
- `source/extensions/filters/udp/`: UDP filters such as DNS filter, UDP proxy, and dynamic modules.
- `source/extensions/clusters/`: Static, strict DNS, logical DNS, EDS, original destination,
  aggregate, dynamic forward proxy, Redis, reverse connection, and related cluster plugins.
- `source/extensions/transport_sockets/`: TLS, raw buffer, QUIC, ALTS, starttls, tap, and other
  transport socket implementations.
- `source/extensions/access_loggers/`, `stat_sinks/`, `tracers/`, `resource_monitors/`,
  `health_checkers/`, `retry/`, `matching/`, `load_balancing_policies/`, `compression/`,
  `formatter/`, `path/`, `request_id/`, `watchdog/`: Other extension points.

Extension registration is driven mainly by:

- `source/extensions/extensions_build_config.bzl`: Maps extension names such as
  `envoy.filters.http.router` to Bazel config targets.
- `source/extensions/all_extensions.bzl`: Combines required extensions with configured extensions
  and exposes helper functions such as `envoy_all_extensions()`, `envoy_all_core_extensions()`, and
  `envoy_all_http_filters()`.

Most extensions should be removable from a site-specific build unless there is a strong reason for
them to be required. Required core extensions are listed separately in `all_extensions.bzl`.

## 7. Tests

`test/` mirrors the production tree closely. This makes test discovery fairly mechanical:

- `source/common/http/...` maps to `test/common/http/...`.
- `source/common/upstream/...` maps to `test/common/upstream/...`.
- `source/server/...` maps to `test/server/...`.
- `source/exe/...` maps to `test/exe/...`.
- `source/extensions/filters/http/foo/...` maps to `test/extensions/filters/http/foo/...`.
- Public interfaces in `envoy/...` often have mocks under `test/mocks/...`.

Major test areas:

- `test/common/`: Unit tests for reusable core implementation code.
- `test/server/`: Server, admin, lifecycle, config validation, and related unit tests.
- `test/exe/`: Executable and startup tests.
- `test/extensions/`: Extension unit tests, mirroring `source/extensions/`.
- `test/integration/`: End-to-end tests using real Envoy server code, fake downstream clients, and
  fake upstream servers.
- `test/mocks/`: Google Mock implementations for public interfaces.
- `test/test_common/`: Shared test utilities, fake objects, fixtures, simulated time, protobuf
  matchers, header-map matchers, and integration helpers.
- `test/fuzz/`: Fuzz harnesses and corpora.
- `test/benchmark/`: Google Benchmark-based microbenchmarks.
- `test/tools/`: Tests for repository tooling such as config load checks, router checks, schema
  validation, and type-whisperer support.

Unit tests are the default for local behavior. Integration tests are appropriate when behavior
depends on real listener/cluster/filter-chain wiring, protocol interactions, xDS updates, admin
surface behavior, or end-to-end request flow.

## 8. Build System and Tooling

Bazel is the main build system. The common developer targets are:

```console
bazel build //source/exe:envoy
bazel build //:envoy
bazel build -c opt envoy
```

Key build files and directories:

- `MODULE.bazel`, `MODULE.bazel.lock`, `WORKSPACE`, `WORKSPACE.bzlmod`: Bazel module/workspace
  entry points.
- `.bazelrc` and `.bazelversion`: Bazel options and expected Bazel/Bazelisk behavior.
- `bazel/envoy_binary.bzl`, `bazel/envoy_library.bzl`, `bazel/envoy_test.bzl`,
  `bazel/envoy_build_system.bzl`: Envoy-specific Bazel macros.
- `bazel/repositories.bzl`, `bazel/repository_locations.bzl`, `bazel/deps.yaml`: External
  dependency definitions and version/location metadata.
- `bazel/external/` and `bazel/foreign_cc/`: BUILD files and patches for third-party dependencies.
- `bazel/platforms/`, `bazel/rbe/`, `bazel/toolchains.bzl`, `bazel/sanitizers.bzl`: Platform,
  remote-build, toolchain, and sanitizer support.
- `tools/`: Developer and repository automation around APIs, formatting, dependency updates, release
  tasks, config checks, extensions, generated docs, and CI helpers.

The root `BUILD` file also defines package groups that control visibility for extension, contrib,
and mobile code. Those visibility groups are part of how Envoy keeps core code from casually
depending on extension implementation details.

## 9. Contrib, Mobile, Docs, and Distribution

`contrib/` contains extensions that are maintained separately from the default core extension set.
It has a contrib executable in `contrib/exe/` and extension families such as Kafka, Golang,
Postgres, MySQL, RocketMQ, SIP, Dynamo, Hyperscan, QAT/KAE private key providers, checksum,
language, Istio, and other contrib-specific modules. Its structure intentionally resembles
`source/extensions/`.

`mobile/` contains Envoy Mobile:

- `mobile/library/cc` and `mobile/library/common`: Core mobile implementation.
- `mobile/library/java`, `kotlin`, `objective-c`, `swift`, `python`, and `jni`: Platform bindings.
- `mobile/examples/...`: Platform examples.
- `mobile/test/...`: Mobile tests by platform/language.
- `mobile/envoy_build_config`: Mobile-specific extension/build configuration.
- `mobile/ci`, `mobile/tools`, `mobile/bazel`, and `mobile/docs`: Mobile CI, tooling, Bazel support,
  and docs.

`docs/` contains public docs and doc tooling:

- `docs/root/`: User-facing documentation, including configuration, operations, FAQ, extending
  Envoy, API docs, getting started content, and examples.
- `docs/tools/` and `docs/tools/protodoc/`: Documentation generation tooling.
- `docs/inventories/`: Versioned documentation inventory files.
- `docs/security/`: Security audit reports and related public security documents.

Packaging and operational support live in:

- `distribution/docker/`: Dockerfile and entrypoint support.
- `distribution/debian/`: Debian package metadata and scripts.
- `distribution/binary/`: Binary distribution support.
- `distribution/dockerhub/`: Docker Hub README assets.
- `changelogs/` and `maintainer/`: Release and maintainer process material.
- `configs/`: Standalone example configurations.
- `restarter/`: Hot restart wrapper script.

## 10. Common Navigation Paths

For a new HTTP filter:

1. Add or update protobuf config under `api/envoy/extensions/filters/http/<name>/...`.
2. Implement the filter under `source/extensions/filters/http/<name>/`.
3. Register the extension in `source/extensions/extensions_build_config.bzl`.
4. Add unit tests under `test/extensions/filters/http/<name>/`.
5. Add integration tests when behavior crosses real Envoy data paths or config/update flows.
6. Update user docs under the relevant `docs/root/configuration/...` section.

For a core HTTP, router, or upstream change:

1. Check `envoy/http`, `envoy/router`, or `envoy/upstream` if the public contract changes.
2. Implement under `source/common/http`, `source/common/router`, or `source/common/upstream`.
3. Update mocks under `test/mocks/` if an interface changed.
4. Add unit tests under the mirrored `test/common/...` directory.
5. Add integration coverage for protocol, xDS, admin, listener, cluster, or request-flow behavior.

For a server startup, admin, or lifecycle change:

1. Inspect `source/exe/` for process entry and startup dispatch.
2. Inspect `source/server/` for bootstrap, workers, admin, hot restart, overload, validation, and
   lifecycle behavior.
3. Add tests in `test/server/`, `test/exe/`, or `test/integration/` based on the behavior's scope.

For an API/config change:

1. Change protobuf definitions under `api/envoy/...`.
2. Update factory/config implementation under `source/extensions/...` or `source/common/config`.
3. Update generated/build metadata as required by the Bazel/API tooling.
4. Add validation, unit, and integration tests as appropriate.
5. Update `docs/` if users need to understand the new or changed config.

For extension build behavior:

1. Check `source/extensions/extensions_build_config.bzl` for the extension-name-to-target mapping.
2. Check `source/extensions/all_extensions.bzl` for required/core/selected extension sets.
3. Check `source/exe/BUILD` to see how the selected extensions are linked into the binary.

## 11. Quick Orientation Checklist

When investigating unfamiliar code:

- Find the API message first if the behavior is configurable: `api/envoy/...`.
- Find the public C++ contract if the behavior crosses subsystems: `envoy/...`.
- Find the implementation in `source/common/`, `source/server/`, or `source/extensions/`.
- Find mirrored tests in `test/common/`, `test/server/`, `test/exe/`, or `test/extensions/`.
- Use `test/integration/` when real Envoy wiring matters.
- Check `source/extensions/extensions_build_config.bzl` and `all_extensions.bzl` for extension
  registration and build inclusion.
- Check `docs/root/` for user-facing documentation tied to configuration behavior.

This pattern is reliable across most of the repository: API contract, public interface, production
implementation, mirrored tests, and documentation/build registration where needed.
