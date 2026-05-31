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

  // Waits for the single upstream request and starts a streaming response.
  void startUpstreamResponse(const Http::TestResponseHeaderMapImpl& headers,
                             const std::string& first_body_chunk) {
    waitForNextUpstreamRequest();
    upstream_request_->encodeHeaders(headers, /*end_stream=*/false);
    upstream_request_->encodeData(first_body_chunk, /*end_stream=*/false);
  }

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
  // 8 byte per-object ring, 64 byte budget.
  const std::string small_ring_buffer_config_{R"EOF(
    name: "envoy.filters.http.cache_v2"
    typed_config:
        "@type": "type.googleapis.com/envoy.extensions.filters.http.cache_v2.v3.CacheV2Config"
        typed_config:
           "@type": "type.googleapis.com/envoy.extensions.http.cache_v2.ring_buffer_http_cache.v3.RingBufferHttpCacheConfig"
           ring_buffer_size_bytes: 8
           max_cache_size_bytes: 64
    )EOF"};
  DateFormatter formatter_{"%a, %d %b %Y %H:%M:%S GMT"};
};

// HTTP/3 is excluded from the cache_v2 integration suite.
INSTANTIATE_TEST_SUITE_P(
    Protocols, RingBufferCacheIntegrationTest,
    testing::ValuesIn(HttpProtocolIntegrationTest::getProtocolTestParamsWithoutHTTP3()),
    HttpProtocolIntegrationTest::protocolTestParamsToString);

// Three simultaneous requests for the same uncached object: only the first goes
// upstream; the other two are coalesced and served from the in-progress entry.
TEST_P(RingBufferCacheIntegrationTest, ParallelRequestsCoalesceOntoOneUpstream) {
  initializeFilter(ring_buffer_config_);

  const Http::TestRequestHeaderMapImpl request_headers = httpRequestHeader("CoalesceProof");
  const std::string first_body_chunk(32, 'a');
  const std::string second_body_chunk(32, 'b');
  const std::string response_body = first_body_chunk + second_body_chunk;
  Http::TestResponseHeaderMapImpl response_headers = httpResponseHeadersForBody(response_body);

  // Fire all three before any upstream response, so requests 2 and 3 arrive while
  // request 1's insert is still in flight.
  auto codec_client_2 = makeHttpConnection(makeClientConnection(lookupPort("http")));
  auto codec_client_3 = makeHttpConnection(makeClientConnection(lookupPort("http")));
  IntegrationStreamDecoderPtr decoder_1 = codec_client_->makeHeaderOnlyRequest(request_headers);
  IntegrationStreamDecoderPtr decoder_2 = codec_client_2->makeHeaderOnlyRequest(request_headers);
  IntegrationStreamDecoderPtr decoder_3 = codec_client_3->makeHeaderOnlyRequest(request_headers);

  // Exactly one upstream response is produced for all three downstreams.
  startUpstreamResponse(response_headers, first_body_chunk);

  // Coalesced followers receive body bytes before the origin response completes.
  decoder_1->waitForBodyData(first_body_chunk.size());
  decoder_2->waitForBodyData(first_body_chunk.size());
  decoder_3->waitForBodyData(first_body_chunk.size());
  EXPECT_EQ(decoder_1->body(), first_body_chunk);
  EXPECT_EQ(decoder_2->body(), first_body_chunk);
  EXPECT_EQ(decoder_3->body(), first_body_chunk);

  upstream_request_->encodeData(second_body_chunk, /*end_stream=*/true);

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

TEST_P(RingBufferCacheIntegrationTest, OversizedResponsePassesThroughAndIsNotCached) {
  initializeFilter(small_ring_buffer_config_);

  // The first client still receives the whole response. The second request
  // proves the oversized completed response was not retained by CacheSessions.
  const Http::TestRequestHeaderMapImpl request_headers = httpRequestHeader("OversizedProof");
  const std::string first_body_chunk = "abcdef";
  const std::string second_body_chunk = "ghij";
  const std::string response_body = first_body_chunk + second_body_chunk;
  Http::TestResponseHeaderMapImpl response_headers = httpResponseHeadersForBody(response_body);

  IntegrationStreamDecoderPtr decoder_1 = codec_client_->makeHeaderOnlyRequest(request_headers);
  startUpstreamResponse(response_headers, first_body_chunk);
  decoder_1->waitForBodyData(first_body_chunk.size());
  EXPECT_EQ(decoder_1->body(), first_body_chunk);
  upstream_request_->encodeData(second_body_chunk, /*end_stream=*/true);
  ASSERT_TRUE(decoder_1->waitForEndStream());
  EXPECT_EQ(decoder_1->body(), response_body);

  // The completed response exceeded the per-entry ring, so the next request is
  // forwarded upstream instead of being served from the in-memory session.
  auto codec_client_2 = makeHttpConnection(makeClientConnection(lookupPort("http")));
  IntegrationStreamDecoderPtr decoder_2 = codec_client_2->makeHeaderOnlyRequest(request_headers);
  const std::string second_response_body = "0123456789";
  simulateUpstreamResponse(httpResponseHeadersForBody(second_response_body), second_response_body);
  ASSERT_TRUE(decoder_2->waitForEndStream());
  EXPECT_EQ(decoder_2->body(), second_response_body);
  codec_client_2->close();
}

} // namespace
} // namespace CacheV2
} // namespace HttpFilters
} // namespace Extensions
} // namespace Envoy
