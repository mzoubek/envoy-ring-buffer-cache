load(
    "//bazel:envoy_build_system.bzl",
    "envoy_cc_extension",
    "envoy_extension_package",
)

licenses(["notice"])  # Apache 2

envoy_extension_package()

envoy_cc_extension(
    name = "config",
    srcs = ["ring_buffer_http_cache.cc"],
    hdrs = ["ring_buffer_http_cache.h"],
    deps = [
        "//envoy/common:exception_lib",
        "//envoy/registry",
        "//source/common/buffer:buffer_lib",
        "//source/common/common:macros",
        "//source/common/http:header_map_lib",
        "//source/common/http:headers_lib",
        "//source/common/protobuf",
        "//source/extensions/filters/http/cache_v2:http_cache_lib",
        "//source/extensions/filters/http/cache_v2:cache_sessions_impl_lib",
        "@abseil-cpp//absl/base",
        "@abseil-cpp//absl/container:flat_hash_map",
        "@abseil-cpp//absl/strings",
        "@abseil-cpp//absl/synchronization",
        "@abseil-cpp//absl/types:optional",
        "@envoy_api//envoy/extensions/http/cache_v2/ring_buffer_http_cache/v3:pkg_cc_proto",
    ],
)
