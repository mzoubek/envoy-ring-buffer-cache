#pragma once

#include <cstdint>
#include <list>
#include <memory>
#include <vector>

#include "envoy/extensions/http/cache_v2/ring_buffer_http_cache/v3/ring_buffer_http_cache.pb.h"

#include "source/common/common/logger.h"
#include "source/common/protobuf/utility.h"
#include "source/extensions/filters/http/cache_v2/http_cache.h"

#include "absl/base/thread_annotations.h"
#include "absl/container/flat_hash_map.h"
#include "absl/strings/string_view.h"
#include "absl/synchronization/mutex.h"

namespace Envoy {
namespace Extensions {
namespace HttpFilters {
namespace CacheV2 {
namespace RingBufferHttpCache {

using ConfigProto =
    envoy::extensions::http::cache_v2::ring_buffer_http_cache::v3::RingBufferHttpCacheConfig;

// Byte-oriented ring buffer that uses absolute offsets. Physical positions are
// calculated as offset % capacity(), so wraparound does not make descriptors
// ambiguous.
class RingBuffer {
public:
  explicit RingBuffer(uint64_t capacity_bytes);

  uint64_t capacity() const { return data_.size(); }
  uint64_t oldestAvailableOffset() const { return oldest_available_offset_; }
  uint64_t nextWriteOffset() const { return next_write_offset_; }

  bool contains(uint64_t start_offset, uint64_t length) const;

  uint64_t write(absl::string_view bytes);
  void read(uint64_t start_offset, uint64_t length, Buffer::Instance& out) const;

private:
  std::vector<char> data_;
  uint64_t oldest_available_offset_ = 0;
  uint64_t next_write_offset_ = 0;
};

// RAM-only HttpCache backend that stores each response body in its own ring.
// While an insert is in progress, the ring acts as a rolling replay window for
// coalesced followers; after completion, only fully retained objects are indexed
// for future cache hits.
class RingBufferHttpCache : public HttpCache, public Logger::Loggable<Logger::Id::cache_filter> {
public:
  // One cached object: live response headers/trailers + metadata, with the body
  // bytes held in a per-object RingBuffer. overflowed_ records that the ring has
  // wrapped past offset 0, so the entry can stream in-flight but must not be
  // committed as a complete future cache hit.
  class Entry {
  public:
    Entry(Http::ResponseHeaderMapPtr response_headers, ResponseMetadata metadata,
          RingBuffer&& body);
    Http::ResponseHeaderMapPtr copyHeaders() const;
    void setHeaders(Http::ResponseHeaderMapPtr response_headers, ResponseMetadata metadata);
    ResponseMetadata metadata() const;
    void appendBody(Buffer::Instance& buffer);
    Buffer::InstancePtr body(AdjustedByteRange range) const;
    uint64_t bodySize() const;
    uint64_t bodyCapacity() const;
    bool overflowed() const;
    Http::ResponseTrailerMapPtr copyTrailers() const;
    void setEndStreamAfterBody(bool end_stream_after_body);
    void setTrailers(Http::ResponseTrailerMapPtr trailers);

  private:
    Http::ResponseHeaderMapPtr response_headers_ ABSL_GUARDED_BY(mu_);
    ResponseMetadata metadata_ ABSL_GUARDED_BY(mu_);
    RingBuffer body_ ABSL_GUARDED_BY(mu_);
    bool overflowed_ ABSL_GUARDED_BY(mu_) = false;
    bool end_stream_after_body_ ABSL_GUARDED_BY(mu_) = false;
    Http::ResponseTrailerMapPtr trailers_ ABSL_GUARDED_BY(mu_);
    mutable absl::Mutex mu_;
  };

  explicit RingBufferHttpCache(const ConfigProto& config);

  // HttpCache
  void lookup(LookupRequest&& request, LookupCallback&& callback) override;
  void insert(Event::Dispatcher& dispatcher, Key key, Http::ResponseHeaderMapPtr headers,
              ResponseMetadata metadata, HttpSourcePtr source,
              std::shared_ptr<CacheProgressReceiver> progress) override;
  void evict(Event::Dispatcher& dispatcher, const Key& key) override;
  void touch(const Key& key, SystemTime timestamp) override;
  void updateHeaders(Event::Dispatcher& dispatcher, const Key& key,
                     const Http::ResponseHeaderMap& updated_headers,
                     const ResponseMetadata& updated_metadata) override;
  CacheInfo cacheInfo() const override;

  static absl::string_view name();

  // Invoked by the insert pump (InsertContext) once a streamed object is fully
  // received, and directly by insert() for header-only responses. Adds the entry
  // to the index, marks it most-recently-used, and evicts to stay within budget.
  void commitEntry(const Key& key, std::shared_ptr<Entry> entry) ABSL_LOCKS_EXCLUDED(mu_);

private:
  // Move the key to the most-recently-used (front) position. No-op if absent.
  void touchLocked(const Key& key) ABSL_EXCLUSIVE_LOCKS_REQUIRED(mu_);
  // Drop the entry from the index + LRU list and reclaim its budget. No-op if absent.
  void removeEntryLocked(const Key& key) ABSL_EXCLUSIVE_LOCKS_REQUIRED(mu_);
  // Evict least-recently-used entries until total footprint is within budget.
  void evictToFitLocked() ABSL_EXCLUSIVE_LOCKS_REQUIRED(mu_);

  // Index value: the cached object plus its position in the recency list, so
  // touch/remove are O(1).
  struct CacheSlot {
    std::shared_ptr<Entry> entry_;
    std::list<Key>::iterator lru_position_;
  };

  const uint64_t max_cache_size_bytes_;
  const uint64_t ring_buffer_size_bytes_;
  mutable absl::Mutex mu_;
  uint64_t total_cached_bytes_ ABSL_GUARDED_BY(mu_) = 0;
  absl::flat_hash_map<Key, CacheSlot, MessageUtil, MessageUtil> entries_ ABSL_GUARDED_BY(mu_);
  // front == most-recently-used, back == least-recently-used (next eviction victim).
  std::list<Key> lru_keys_ ABSL_GUARDED_BY(mu_);
};

} // namespace RingBufferHttpCache
} // namespace CacheV2
} // namespace HttpFilters
} // namespace Extensions
} // namespace Envoy
