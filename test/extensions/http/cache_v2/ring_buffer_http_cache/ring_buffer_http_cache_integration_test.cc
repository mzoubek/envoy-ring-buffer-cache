#include <string>

#include "envoy/common/optref.h"

#include "source/extensions/filters/http/cache_v2/cache_custom_headers.h"

#include "test/integration/http_protocol_integration.h"
#include "test/test_common/simulated_time_system.h"

namespace Envoy {
namespace Extensions {
namespace HttpFilters {
namespace CacheV2 {
namespace {

// Minimal cache-filter integration harness (modeled on the cache_v2
// cache_filter_integration_test) wired to the ring_buffer_http_cache backend, to
// prove that concurrent misses for the same key coalesce onto a single upstream
// request (the thundering-herd requirement).
class RingBufferCacheIntegrationTest : public Event::TestUsingSimulatedTime,
                                       public HttpProtocolIntegrationTest {
public:
  void SetUp() override {
    useAccessLog("%RESPONSE_FLAGS% %RESPONSE_CODE_DETAILS%");
    simTime().setSystemTime(std::chrono::hours(1));
  }

  void TearDown() override {
    cleanupUpstreamAndDownstream();
    HttpProtocolIntegrationTest::TearDown();
  }

  void initializeFilter(const std::string& config) {
    config_helper_.prependFilter(config);
    initialize();
    codec_client_ = makeHttpConnection(makeClientConnection((lookupPort("http"))));
  }

  Http::TestRequestHeaderMapImpl httpRequestHeader(absl::string_view authority) {
    return {{":method", "GET"},
            {":path", absl::StrCat("/", protocolTestParamsToString({GetParam(), 0}))},
            {":scheme", "http"},
            {":authority", std::string(authority)}};
  }

  Http::TestResponseHeaderMapImpl httpResponseHeadersForBody(const std::string& body) {
    return {{":status", "200"},
            {"date", formatter_.now(simTime())},
            {"cache-control", "public,max-age=3600"},
            {"content-length", std::to_string(body.size())}};
  }

  // Waits for the single upstream request and replies with headers + body.
  void simulateUpstreamResponse(const Http::TestResponseHeaderMapImpl& headers,
                                const std::string& body) {
    waitForNextUpstreamRequest();
    upstream_request_->encodeHeaders(headers, /*end_stream=*/false);
    upstream_request_->encodeData(body, /*end_stream=*/true);
  }

  // 1 MiB per-object ring, 64 MiB budget.
  const std::string ring_buffer_config_{R"EOF(
    name: "envoy.filters.http.cache_v2"
    typed_config:
        "@type": "type.googleapis.com/envoy.extensions.filters.http.cache_v2.v3.CacheV2Config"
        typed_config:
           "@type": "type.googleapis.com/envoy.extensions.http.cache_v2.ring_buffer_http_cache.v3.RingBufferHttpCacheConfig"
           ring_buffer_size_bytes: 1048576
           max_cache_size_bytes: 67108864
    )EOF"};
  DateFormatter formatter_{"%a, %d %b %Y %H:%M:%S GMT"};
};

// TODO(#26236): HTTP/3 is excluded from the cache_v2 integration suite.
INSTANTIATE_TEST_SUITE_P(
    Protocols, RingBufferCacheIntegrationTest,
    testing::ValuesIn(HttpProtocolIntegrationTest::getProtocolTestParamsWithoutHTTP3()),
    HttpProtocolIntegrationTest::protocolTestParamsToString);

// Three simultaneous requests for the same uncached object: only the first goes
// upstream; the other two are coalesced and served from the in-progress entry.
TEST_P(RingBufferCacheIntegrationTest, ParallelRequestsCoalesceOntoOneUpstream) {
  initializeFilter(ring_buffer_config_);

  const Http::TestRequestHeaderMapImpl request_headers = httpRequestHeader("CoalesceProof");
  const std::string response_body(64, 'a');
  Http::TestResponseHeaderMapImpl response_headers = httpResponseHeadersForBody(response_body);

  // Fire all three before any upstream response, so requests 2 and 3 arrive while
  // request 1's insert is still in flight.
  auto codec_client_2 = makeHttpConnection(makeClientConnection(lookupPort("http")));
  auto codec_client_3 = makeHttpConnection(makeClientConnection(lookupPort("http")));
  IntegrationStreamDecoderPtr decoder_1 = codec_client_->makeHeaderOnlyRequest(request_headers);
  IntegrationStreamDecoderPtr decoder_2 = codec_client_2->makeHeaderOnlyRequest(request_headers);
  IntegrationStreamDecoderPtr decoder_3 = codec_client_3->makeHeaderOnlyRequest(request_headers);

  // Exactly one upstream response is produced for all three downstreams.
  simulateUpstreamResponse(response_headers, response_body);

  ASSERT_TRUE(decoder_1->waitForEndStream());
  ASSERT_TRUE(decoder_2->waitForEndStream());
  ASSERT_TRUE(decoder_3->waitForEndStream());

  // All three receive the full body...
  EXPECT_THAT(decoder_1->headers(), IsSupersetOfHeaders(response_headers));
  EXPECT_EQ(decoder_1->body(), response_body);
  EXPECT_EQ(decoder_2->body(), response_body);
  EXPECT_EQ(decoder_3->body(), response_body);

  // ...but only one went upstream: the inserter has no Age header; the two served
  // from the shared entry do. (Which one inserts depends on resolution order.)
  EXPECT_THAT(decoder_1->headers().get(Http::CustomHeaders::get().Age).size() +
                  decoder_2->headers().get(Http::CustomHeaders::get().Age).size() +
                  decoder_3->headers().get(Http::CustomHeaders::get().Age).size(),
              testing::Eq(2));

  codec_client_2->close();
  codec_client_3->close();

  // Access logs confirm one upstream insert + two cache-served responses.
  simTime().advanceTimeWait(Seconds(1));
  EXPECT_THAT(waitForAccessLog(access_log_name_, 0, true),
              testing::HasSubstr("RFCF cache.insert_via_upstream"));
  EXPECT_THAT(waitForAccessLog(access_log_name_, 1, true),
              testing::HasSubstr("RFCF cache.response_from_cache_filter"));
  EXPECT_THAT(waitForAccessLog(access_log_name_, 2, true),
              testing::HasSubstr("RFCF cache.response_from_cache_filter"));
}

} // namespace
} // namespace CacheV2
} // namespace HttpFilters
} // namespace Extensions
} // namespace Envoy
