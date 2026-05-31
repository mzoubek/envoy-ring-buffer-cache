#include "envoy/http/header_map.h"
#include "envoy/registry/registry.h"

#include "source/common/buffer/buffer_impl.h"
#include "source/common/http/header_map_impl.h"
#include "source/extensions/filters/http/cache_v2/cache_sessions.h"
#include "source/extensions/http/cache_v2/ring_buffer_http_cache/ring_buffer_http_cache.h"

#include "test/extensions/filters/http/cache_v2/http_cache_implementation_test_common.h"
#include "test/extensions/filters/http/cache_v2/mocks.h"
#include "test/mocks/server/factory_context.h"
#include "test/test_common/status_utility.h"
#include "test/test_common/utility.h"

#include "gtest/gtest.h"

namespace Envoy {
namespace Extensions {
namespace HttpFilters {
namespace CacheV2 {
namespace {

using Cache = RingBufferHttpCache::RingBufferHttpCache;
using RingBuffer = RingBufferHttpCache::RingBuffer;
using ConfigProto = RingBufferHttpCache::ConfigProto;
using ::testing::_;
using ::testing::IsNull;
using ::testing::Mock;
using ::testing::MockFunction;
using ::testing::NotNull;
using ::testing::Pointee;

ConfigProto makeConfig(uint64_t ring_buffer_size_bytes, uint64_t max_cache_size_bytes) {
  ConfigProto config;
  config.set_ring_buffer_size_bytes(ring_buffer_size_bytes);
  config.set_max_cache_size_bytes(max_cache_size_bytes);
  return config;
}

// ---- Conformance: run the shared HttpCache test suite against our backend. ----

class RingBufferHttpCacheTestDelegate : public HttpCacheTestDelegate {
public:
  // Sized so the conformance objects all fit their ring and nothing is evicted.
  RingBufferHttpCacheTestDelegate() : cache_(makeConfig(1024 * 1024, 64 * 1024 * 1024)) {}
  HttpCache& cache() override { return cache_; }

private:
  Cache cache_;
};

INSTANTIATE_TEST_SUITE_P(RingBufferHttpCacheTest, HttpCacheImplementationTest,
                         testing::Values(std::make_unique<RingBufferHttpCacheTestDelegate>),
                         [](const testing::TestParamInfo<HttpCacheImplementationTest::ParamType>&) {
                           return "RingBufferHttpCache";
                         });

// ---- The factory is registered and reachable by its config type. ----

TEST(Registration, GetFactory) {
  HttpCacheFactory* factory = Registry::FactoryRegistry<HttpCacheFactory>::getFactoryByType(
      "envoy.extensions.http.cache_v2.ring_buffer_http_cache.v3.RingBufferHttpCacheConfig");
  ASSERT_NE(factory, nullptr);

  ConfigProto typed_config = makeConfig(1024, 4096);
  envoy::extensions::filters::http::cache_v2::v3::CacheV2Config config;
  config.mutable_typed_config()->PackFrom(typed_config);
  testing::NiceMock<Server::Configuration::MockFactoryContext> factory_context;
  auto cache = factory->getCache(config, factory_context);
  ASSERT_OK(cache);
  EXPECT_EQ((*cache)->cacheInfo().name_, "envoy.extensions.http.cache_v2.ring_buffer_http_cache");
}

// ---- RingBuffer: absolute offsets stay unambiguous across wraparound. ----

TEST(RingBufferTest, UsesAbsoluteOffsetsAcrossWraparound) {
  RingBuffer ring_buffer(8);

  EXPECT_EQ(0, ring_buffer.write("abcdef"));
  EXPECT_TRUE(ring_buffer.contains(0, 6));
  EXPECT_EQ(6, ring_buffer.write("ghij"));
  EXPECT_EQ(2, ring_buffer.oldestAvailableOffset());
  EXPECT_EQ(10, ring_buffer.nextWriteOffset());
  EXPECT_FALSE(ring_buffer.contains(0, 6)); // 'a','b' were overwritten.
  EXPECT_TRUE(ring_buffer.contains(2, 8));

  Buffer::OwnedImpl out;
  ring_buffer.read(2, 8, out);
  EXPECT_EQ("cdefghij", out.toString());
}

TEST(RingBufferTest, SingleWriteLargerThanCapacityKeepsNewestBytes) {
  RingBuffer ring_buffer(8);

  EXPECT_EQ(0, ring_buffer.write("abcdefghij"));
  EXPECT_EQ(2, ring_buffer.oldestAvailableOffset());
  EXPECT_EQ(10, ring_buffer.nextWriteOffset());
  EXPECT_FALSE(ring_buffer.contains(0, 8));
  EXPECT_TRUE(ring_buffer.contains(2, 8));

  Buffer::OwnedImpl out;
  ring_buffer.read(2, 8, out);
  EXPECT_EQ("cdefghij", out.toString());
}

// ---- LRU eviction + recency, driven directly through commitEntry/touch/lookup. ----

class RingBufferHttpCacheLruTest : public testing::Test {
protected:
  // ring=128, budget=256 -> at most two entries (each costs one full ring).
  RingBufferHttpCacheLruTest()
      : api_(Api::createApiForTest()), dispatcher_(api_->allocateDispatcher("lru_test")),
        cache_(makeConfig(128, 256)) {}

  std::shared_ptr<Cache::Entry> makeEntry() {
    return std::make_shared<Cache::Entry>(Http::ResponseHeaderMapImpl::create(), ResponseMetadata{},
                                          RingBuffer(128));
  }

  Key makeKey(absl::string_view path) {
    Key key;
    key.set_path(std::string(path));
    return key;
  }

  // lookup() invokes its callback synchronously, so we can read the result inline.
  bool hasEntry(const Key& key) {
    bool populated = false;
    Key key_copy = key;
    cache_.lookup(LookupRequest(std::move(key_copy), *dispatcher_),
                  [&populated](absl::StatusOr<LookupResult>&& result) {
                    populated = result.ok() && result->populated();
                  });
    return populated;
  }

  Api::ApiPtr api_;
  Event::DispatcherPtr dispatcher_;
  Cache cache_;
};

TEST_F(RingBufferHttpCacheLruTest, EvictsLeastRecentlyUsedWhenOverBudget) {
  Key k1 = makeKey("/1"), k2 = makeKey("/2"), k3 = makeKey("/3");
  cache_.commitEntry(k1, makeEntry());
  cache_.commitEntry(k2, makeEntry()); // budget full; k1 is now least-recently-used.
  cache_.commitEntry(k3, makeEntry()); // over budget -> evict k1.

  EXPECT_FALSE(hasEntry(k1));
  EXPECT_TRUE(hasEntry(k2));
  EXPECT_TRUE(hasEntry(k3));
}

TEST_F(RingBufferHttpCacheLruTest, TouchPromotesEntryAwayFromEviction) {
  Key k1 = makeKey("/1"), k2 = makeKey("/2"), k3 = makeKey("/3");
  cache_.commitEntry(k1, makeEntry());
  cache_.commitEntry(k2, makeEntry());
  cache_.touch(k1, SystemTime{});      // timestamp is ignored; promotes k1, so k2 becomes LRU.
  cache_.commitEntry(k3, makeEntry()); // over budget -> evict k2.

  EXPECT_TRUE(hasEntry(k1));
  EXPECT_FALSE(hasEntry(k2));
  EXPECT_TRUE(hasEntry(k3));
}

// ---- Oversized responses roll through the ring but are abandoned for future hits. ----

class RingBufferHttpCacheOversizedTest : public testing::Test {
protected:
  RingBufferHttpCacheOversizedTest()
      : api_(Api::createApiForTest()), dispatcher_(api_->allocateDispatcher("oversized_test")),
        cache_(makeConfig(8, 64)) {}

  Key makeKey() {
    Key key;
    key.set_host("example.com");
    key.set_path("/oversized");
    return key;
  }

  bool hasEntry(const Key& key) {
    bool populated = false;
    Key key_copy = key;
    cache_.lookup(LookupRequest(std::move(key_copy), *dispatcher_),
                  [&populated](absl::StatusOr<LookupResult>&& result) {
                    populated = result.ok() && result->populated();
                  });
    return populated;
  }

  Api::ApiPtr api_;
  Event::DispatcherPtr dispatcher_;
  Cache cache_;
};

TEST_F(RingBufferHttpCacheOversizedTest, WrapsInFlightBodyAndDoesNotCommitOversizedEntry) {
  // First chunk fits, second chunk pushes the object past the 8 byte capacity.
  // The newest 8 bytes remain readable, while the overwritten prefix resets.
  Http::TestResponseHeaderMapImpl response_headers{{":status", "200"},
                                                   {"date", "Mon, 01 Jan 2024 00:00:00 GMT"},
                                                   {"cache-control", "public,max-age=3600"},
                                                   {"content-length", "10"}};
  auto source = std::make_unique<MockHttpSource>();
  GetBodyCallback get_body_1;
  GetBodyCallback get_body_2;
  EXPECT_CALL(*source, getBody(_, _))
      .WillOnce([&](AdjustedByteRange range, GetBodyCallback cb) {
        EXPECT_EQ(range.begin(), 0);
        EXPECT_EQ(range.end(), 8);
        get_body_1 = std::move(cb);
      })
      .WillOnce([&](AdjustedByteRange range, GetBodyCallback cb) {
        EXPECT_EQ(range.begin(), 6);
        EXPECT_EQ(range.end(), 14);
        get_body_2 = std::move(cb);
      });

  auto progress = std::make_shared<MockCacheProgressReceiver>();
  CacheReaderPtr cache_reader;
  EXPECT_CALL(*progress, onHeadersInserted(_, HeaderMapEqualIgnoreOrder(&response_headers), false))
      .WillOnce([&cache_reader](CacheReaderPtr reader, Http::ResponseHeaderMapPtr, bool) {
        cache_reader = std::move(reader);
      });
  Key key = makeKey();
  cache_.insert(*dispatcher_, key,
                Http::createHeaderMap<Http::ResponseHeaderMapImpl>(response_headers),
                ResponseMetadata{}, std::move(source), progress);
  ASSERT_THAT(get_body_1, NotNull());
  ASSERT_THAT(cache_reader, NotNull());

  EXPECT_CALL(*progress, onBodyInserted(AdjustedByteRange(0, 6), false));
  get_body_1(std::make_unique<Buffer::OwnedImpl>("abcdef"), EndStream::More);
  dispatcher_->run(Event::Dispatcher::RunType::Block);
  ASSERT_THAT(get_body_2, NotNull());
  Mock::VerifyAndClearExpectations(progress.get());

  EXPECT_CALL(*progress, onBodyInserted(AdjustedByteRange(6, 10), true));
  EXPECT_CALL(*progress, onInsertAbandoned());
  get_body_2(std::make_unique<Buffer::OwnedImpl>("ghij"), EndStream::End);
  Mock::VerifyAndClearExpectations(progress.get());

  MockFunction<void(Buffer::InstancePtr, EndStream)> available_body_callback;
  EXPECT_CALL(available_body_callback,
              Call(Pointee(BufferStringEqual("cdefghij")), EndStream::More));
  cache_reader->getBody(*dispatcher_, AdjustedByteRange(2, 10),
                        available_body_callback.AsStdFunction());

  MockFunction<void(Buffer::InstancePtr, EndStream)> overwritten_body_callback;
  EXPECT_CALL(overwritten_body_callback, Call(IsNull(), EndStream::Reset));
  cache_reader->getBody(*dispatcher_, AdjustedByteRange(0, 6),
                        overwritten_body_callback.AsStdFunction());

  EXPECT_FALSE(hasEntry(key));
}

} // namespace
} // namespace CacheV2
} // namespace HttpFilters
} // namespace Extensions
} // namespace Envoy
