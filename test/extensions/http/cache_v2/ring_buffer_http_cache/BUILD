load("//bazel:envoy_build_system.bzl", "envoy_package")
load(
    "//test/extensions:extensions_build_system.bzl",
    "envoy_extension_cc_test",
)

licenses(["notice"])  # Apache 2

envoy_package()

envoy_extension_cc_test(
    name = "ring_buffer_http_cache_integration_test",
    size = "large",
    srcs = ["ring_buffer_http_cache_integration_test.cc"],
    extension_names = [
        "envoy.filters.http.cache_v2",
        "envoy.extensions.http.cache_v2.ring_buffer_http_cache",
    ],
    rbe_pool = "6gig",
    deps = [
        "//source/extensions/filters/http/cache_v2:config",
        "//source/extensions/http/cache_v2/ring_buffer_http_cache:config",
        "//test/integration:http_protocol_integration_lib",
        "//test/test_common:simulated_time_system_lib",
    ],
)

envoy_extension_cc_test(
    name = "ring_buffer_http_cache_test",
    srcs = ["ring_buffer_http_cache_test.cc"],
    extension_names = ["envoy.extensions.http.cache_v2.ring_buffer_http_cache"],
    rbe_pool = "6gig",
    deps = [
        "//source/common/buffer:buffer_lib",
        "//source/common/http:header_map_lib",
        "//source/extensions/filters/http/cache_v2:cache_entry_utils_lib",
        "//source/extensions/http/cache_v2/ring_buffer_http_cache:config",
        "//test/extensions/filters/http/cache_v2:http_cache_implementation_test_common_lib",
        "//test/extensions/filters/http/cache_v2:mocks",
        "//test/mocks/server:factory_context_mocks",
        "//test/test_common:status_utility_lib",
        "//test/test_common:utility_lib",
    ],
)
