#include "source/extensions/http/cache_v2/ring_buffer_http_cache/ring_buffer_http_cache.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <list>
#include <memory>
#include <utility>

#include "envoy/common/exception.h"
#include "envoy/registry/registry.h"

#include "source/common/buffer/buffer_impl.h"
#include "source/common/http/header_map_impl.h"
#include "source/common/protobuf/utility.h"
#include "source/extensions/filters/http/cache_v2/cache_progress_receiver.h"
#include "source/extensions/filters/http/cache_v2/cache_sessions.h"

#include "absl/status/status.h"
#include "absl/synchronization/mutex.h"

namespace Envoy {
namespace Extensions {
namespace HttpFilters {
namespace CacheV2 {
namespace RingBufferHttpCache {
namespace {

size_t validatedRingBufferCapacity(uint64_t capacity_bytes) {
  if (capacity_bytes == 0 || capacity_bytes > std::numeric_limits<size_t>::max()) {
    throw EnvoyException("ring_buffer_size_bytes must be greater than 0");
  }
  return static_cast<size_t>(capacity_bytes);
}

constexpr uint64_t InsertReadChunkSize = 512 * 1024;

// Serves body ranges to coalesced followers out of a (possibly still-filling)
// Entry. Co-owns the Entry, so reads stay valid even after the entry is evicted.
class RingBufferHttpCacheReader : public CacheReader {
public:
  explicit RingBufferHttpCacheReader(std::shared_ptr<RingBufferHttpCache::Entry> entry)
      : entry_(std::move(entry)) {}
  void getBody(Event::Dispatcher&, AdjustedByteRange range, GetBodyCallback&& callback) override {
    Buffer::InstancePtr body = entry_->body(range);
    const EndStream end_stream = body == nullptr ? EndStream::Reset : EndStream::More;
    callback(std::move(body), end_stream);
  }

private:
  std::shared_ptr<RingBufferHttpCache::Entry> entry_;
};

// Pulls the response body from the upstream HttpSource one chunk at a time,
// appends each chunk to the Entry's ring, and announces progress so followers
// can stream as bytes arrive. Self-owned: deletes itself on a terminal event.
class InsertContext {
public:
  static void start(std::shared_ptr<RingBufferHttpCache::Entry> entry,
                    std::shared_ptr<CacheProgressReceiver> progress_receiver,
                    Event::Dispatcher& dispatcher, HttpSourcePtr source, RingBufferHttpCache& cache,
                    Key key);

private:
  InsertContext(std::shared_ptr<RingBufferHttpCache::Entry> entry,
                std::shared_ptr<CacheProgressReceiver> progress_receiver,
                Event::Dispatcher& dispatcher, HttpSourcePtr source, RingBufferHttpCache& cache,
                Key key);
  void getBody(uint64_t start_offset);
  void onBody(AdjustedByteRange range, Buffer::InstancePtr buffer, EndStream end_stream);
  void onTrailers(Http::ResponseTrailerMapPtr trailers, EndStream end_stream);

  std::shared_ptr<RingBufferHttpCache::Entry> entry_;
  std::shared_ptr<CacheProgressReceiver> progress_receiver_;
  Event::Dispatcher& dispatcher_;
  HttpSourcePtr source_;
  RingBufferHttpCache& cache_;
  Key key_;
  const uint64_t read_chunk_size_;
};

void InsertContext::start(std::shared_ptr<RingBufferHttpCache::Entry> entry,
                          std::shared_ptr<CacheProgressReceiver> progress_receiver,
                          Event::Dispatcher& dispatcher, HttpSourcePtr source,
                          RingBufferHttpCache& cache, Key key) {
  auto ctx = new InsertContext(std::move(entry), std::move(progress_receiver), dispatcher,
                               std::move(source), cache, std::move(key));
  ctx->getBody(0);
}

InsertContext::InsertContext(std::shared_ptr<RingBufferHttpCache::Entry> entry,
                             std::shared_ptr<CacheProgressReceiver> progress_receiver,
                             Event::Dispatcher& dispatcher, HttpSourcePtr source,
                             RingBufferHttpCache& cache, Key key)
    : entry_(std::move(entry)), progress_receiver_(std::move(progress_receiver)),
      dispatcher_(dispatcher), source_(std::move(source)), cache_(cache), key_(std::move(key)),
      read_chunk_size_(std::min<uint64_t>(InsertReadChunkSize, entry_->bodyCapacity())) {}

void InsertContext::getBody(uint64_t start_offset) {
  AdjustedByteRange range(start_offset, start_offset + read_chunk_size_);
  source_->getBody(range, [this, range](Buffer::InstancePtr buffer, EndStream end_stream) {
    onBody(range, std::move(buffer), end_stream);
  });
}

void InsertContext::onBody(AdjustedByteRange range, Buffer::InstancePtr buffer,
                           EndStream end_stream) {
  if (end_stream == EndStream::Reset) {
    progress_receiver_->onInsertFailed(absl::UnavailableError("upstream reset"));
    delete this;
    return;
  }
  if (end_stream == EndStream::End) {
    entry_->setEndStreamAfterBody(true);
  }
  if (buffer) {
    ASSERT(range.length() >= buffer->length());
    range = AdjustedByteRange(range.begin(), range.begin() + buffer->length());
    entry_->appendBody(*buffer);
  } else if (end_stream == EndStream::More) {
    // Neither a buffer nor End means the upstream wants to deliver trailers next.
    return source_->getTrailers([this](Http::ResponseTrailerMapPtr trailers, EndStream end_stream) {
      onTrailers(std::move(trailers), end_stream);
    });
  } else {
    range = AdjustedByteRange(0, entry_->bodySize());
  }
  progress_receiver_->onBodyInserted(std::move(range), end_stream == EndStream::End);
  if (end_stream != EndStream::End) {
    return dispatcher_.post([this, next_offset = range.end()]() { getBody(next_offset); });
  }
  // Body complete with no trailers: only fully retained objects are safe future hits.
  if (entry_->overflowed()) {
    progress_receiver_->onInsertAbandoned();
  } else {
    cache_.commitEntry(key_, entry_);
  }
  delete this;
}

void InsertContext::onTrailers(Http::ResponseTrailerMapPtr trailers, EndStream end_stream) {
  if (end_stream == EndStream::Reset) {
    progress_receiver_->onInsertFailed(absl::UnavailableError("upstream reset during trailers"));
  } else {
    entry_->setTrailers(std::move(trailers));
    progress_receiver_->onTrailersInserted(entry_->copyTrailers());
    if (entry_->overflowed()) {
      progress_receiver_->onInsertAbandoned();
    } else {
      cache_.commitEntry(key_, entry_);
    }
  }
  delete this;
}

} // namespace

RingBuffer::RingBuffer(uint64_t capacity_bytes)
    : data_(validatedRingBufferCapacity(capacity_bytes)) {}

bool RingBuffer::contains(uint64_t start_offset, uint64_t length) const {
  if (length > capacity() || start_offset < oldest_available_offset_ ||
      start_offset > next_write_offset_) {
    return false;
  }
  return length <= next_write_offset_ - start_offset;
}

uint64_t RingBuffer::write(absl::string_view bytes) {
  const uint64_t start_offset = next_write_offset_;
  const uint64_t original_size = bytes.size();
  if (bytes.empty()) {
    return start_offset;
  }

  // A single upstream chunk can be larger than the ring. Keep only the newest
  // capacity() bytes while still advancing absolute offsets by the full chunk.
  uint64_t stored_start_offset = start_offset;
  if (bytes.size() > capacity()) {
    bytes.remove_prefix(bytes.size() - capacity());
    stored_start_offset = start_offset + original_size - bytes.size();
  }

  const uint64_t physical_offset = stored_start_offset % capacity();
  const uint64_t first_chunk_size = std::min<uint64_t>(bytes.size(), capacity() - physical_offset);
  memcpy(&data_[physical_offset], bytes.data(), first_chunk_size);
  if (first_chunk_size < bytes.size()) {
    memcpy(&data_[0], bytes.data() + first_chunk_size, bytes.size() - first_chunk_size);
  }

  next_write_offset_ = start_offset + original_size;
  oldest_available_offset_ = next_write_offset_ > capacity() ? next_write_offset_ - capacity() : 0;
  return start_offset;
}

void RingBuffer::read(uint64_t start_offset, uint64_t length, Buffer::Instance& out) const {
  ASSERT(contains(start_offset, length));
  uint64_t remaining = length;
  uint64_t read_offset = start_offset;
  while (remaining > 0) {
    const uint64_t physical_offset = read_offset % capacity();
    const uint64_t chunk_size = std::min<uint64_t>(remaining, capacity() - physical_offset);
    out.add(&data_[physical_offset], chunk_size);
    read_offset += chunk_size;
    remaining -= chunk_size;
  }
}

RingBufferHttpCache::Entry::Entry(Http::ResponseHeaderMapPtr response_headers,
                                  ResponseMetadata metadata, RingBuffer&& body)
    : response_headers_(std::move(response_headers)), metadata_(std::move(metadata)),
      body_(std::move(body)) {}

Http::ResponseHeaderMapPtr RingBufferHttpCache::Entry::copyHeaders() const {
  absl::ReaderMutexLock lock(&mu_);
  return Http::createHeaderMap<Http::ResponseHeaderMapImpl>(*response_headers_);
}

Http::ResponseTrailerMapPtr RingBufferHttpCache::Entry::copyTrailers() const {
  absl::ReaderMutexLock lock(&mu_);
  if (trailers_ != nullptr) {
    return Http::createHeaderMap<Http::ResponseTrailerMapImpl>(*trailers_);
  }
  return nullptr;
}

ResponseMetadata RingBufferHttpCache::Entry::metadata() const {
  absl::ReaderMutexLock lock(&mu_);
  return metadata_;
}

void RingBufferHttpCache::Entry::appendBody(Buffer::Instance& buffer) {
  absl::WriterMutexLock lock(&mu_);
  // RingBuffer::write needs one contiguous view; Buffer::Instance is a chain of
  // slices, so linearize it. (Zero-copy alternative: iterate getRawSlices().)
  body_.write(buffer.toString());
  overflowed_ = body_.nextWriteOffset() > body_.capacity();
}

Buffer::InstancePtr RingBufferHttpCache::Entry::body(AdjustedByteRange range) const {
  absl::ReaderMutexLock lock(&mu_);
  if (!body_.contains(range.begin(), range.length())) {
    return nullptr;
  }
  auto out = std::make_unique<Buffer::OwnedImpl>();
  body_.read(range.begin(), range.length(), *out);
  return out;
}

uint64_t RingBufferHttpCache::Entry::bodySize() const {
  absl::ReaderMutexLock lock(&mu_);
  return body_.nextWriteOffset();
}

uint64_t RingBufferHttpCache::Entry::bodyCapacity() const {
  absl::ReaderMutexLock lock(&mu_);
  return body_.capacity();
}

bool RingBufferHttpCache::Entry::overflowed() const {
  absl::ReaderMutexLock lock(&mu_);
  return overflowed_;
}

void RingBufferHttpCache::Entry::setHeaders(Http::ResponseHeaderMapPtr response_headers,
                                            ResponseMetadata metadata) {
  absl::WriterMutexLock lock(&mu_);
  response_headers_ = std::move(response_headers);
  metadata_ = std::move(metadata);
}

void RingBufferHttpCache::Entry::setEndStreamAfterBody(bool end_stream_after_body) {
  absl::WriterMutexLock lock(&mu_);
  end_stream_after_body_ = end_stream_after_body;
}

void RingBufferHttpCache::Entry::setTrailers(Http::ResponseTrailerMapPtr trailers) {
  absl::WriterMutexLock lock(&mu_);
  trailers_ = std::move(trailers);
}

RingBufferHttpCache::RingBufferHttpCache(const ConfigProto& config)
    : max_cache_size_bytes_(config.max_cache_size_bytes()),
      ring_buffer_size_bytes_(config.ring_buffer_size_bytes()) {
  // Guarantees a single max-sized object always fits, so eviction can always
  // make room and never has to drop the entry currently being committed.
  if (max_cache_size_bytes_ < ring_buffer_size_bytes_) {
    throw EnvoyException("max_cache_size_bytes must be >= ring_buffer_size_bytes");
  }
}

void RingBufferHttpCache::lookup(LookupRequest&& request, LookupCallback&& callback) {
  LookupResult result;
  {
    absl::WriterMutexLock lock(&mu_);
    auto it = entries_.find(request.key());
    if (it != entries_.end()) {
      const std::shared_ptr<Entry>& entry = it->second.entry_;
      result.cache_reader_ = std::make_unique<RingBufferHttpCacheReader>(entry);
      result.response_headers_ = entry->copyHeaders();
      result.response_metadata_ = entry->metadata();
      result.response_trailers_ = entry->copyTrailers();
      result.body_length_ = entry->bodySize();
      // A hit is an access; keep recency correct without relying on touch().
      touchLocked(request.key());
    }
  }
  // Called outside the lock; LookupCallback is thread-safe and a default-built
  // (empty) LookupResult reports a miss via populated() == false.
  callback(std::move(result));
}

void RingBufferHttpCache::insert(Event::Dispatcher& dispatcher, Key key,
                                 Http::ResponseHeaderMapPtr headers, ResponseMetadata metadata,
                                 HttpSourcePtr source,
                                 std::shared_ptr<CacheProgressReceiver> progress) {
  auto entry = std::make_shared<Entry>(Http::createHeaderMap<Http::ResponseHeaderMapImpl>(*headers),
                                       std::move(metadata), RingBuffer(ring_buffer_size_bytes_));
  if (source) {
    // Hand a reader to the session now so followers stream as bytes arrive; the
    // pump commits the entry to the map once the body (and trailers) complete.
    progress->onHeadersInserted(std::make_unique<RingBufferHttpCacheReader>(entry),
                                std::move(headers), false);
    InsertContext::start(entry, std::move(progress), dispatcher, std::move(source), *this,
                         std::move(key));
  } else {
    // Header-only response: already complete, commit immediately.
    commitEntry(key, entry);
    progress->onHeadersInserted(nullptr, std::move(headers), true);
  }
}

void RingBufferHttpCache::evict(Event::Dispatcher&, const Key& key) {
  absl::WriterMutexLock lock(&mu_);
  removeEntryLocked(key);
}

void RingBufferHttpCache::touch(const Key& key, SystemTime) {
  absl::WriterMutexLock lock(&mu_);
  touchLocked(key);
}

void RingBufferHttpCache::updateHeaders(Event::Dispatcher&, const Key& key,
                                        const Http::ResponseHeaderMap& updated_headers,
                                        const ResponseMetadata& updated_metadata) {
  absl::WriterMutexLock lock(&mu_);
  auto it = entries_.find(key);
  if (it != entries_.end()) {
    it->second.entry_->setHeaders(
        Http::createHeaderMap<Http::ResponseHeaderMapImpl>(updated_headers), updated_metadata);
  }
}

void RingBufferHttpCache::commitEntry(const Key& key, std::shared_ptr<Entry> entry) {
  absl::WriterMutexLock lock(&mu_);
  // Replace any prior entry for this key (e.g. revalidation-failed re-fetch).
  if (entries_.contains(key)) {
    removeEntryLocked(key);
  }
  lru_keys_.push_front(key);
  entries_[key] = CacheSlot{std::move(entry), lru_keys_.begin()};
  // Account by the ring's full capacity, not bodySize(): the ring is pre-allocated,
  // so that is the entry's real footprint regardless of how full it is.
  total_cached_bytes_ += ring_buffer_size_bytes_;
  evictToFitLocked();
}

void RingBufferHttpCache::touchLocked(const Key& key) {
  auto it = entries_.find(key);
  if (it != entries_.end()) {
    // Splice the node to the front; the stored iterator stays valid.
    lru_keys_.splice(lru_keys_.begin(), lru_keys_, it->second.lru_position_);
  }
}

void RingBufferHttpCache::removeEntryLocked(const Key& key) {
  auto it = entries_.find(key);
  if (it == entries_.end()) {
    return;
  }
  lru_keys_.erase(it->second.lru_position_);
  entries_.erase(it);
  total_cached_bytes_ -= ring_buffer_size_bytes_;
}

void RingBufferHttpCache::evictToFitLocked() {
  while (total_cached_bytes_ > max_cache_size_bytes_ && !lru_keys_.empty()) {
    // Copy: removeEntryLocked erases the back node, invalidating a reference to it.
    Key victim = lru_keys_.back();
    removeEntryLocked(victim);
  }
}

absl::string_view RingBufferHttpCache::name() {
  return "envoy.extensions.http.cache_v2.ring_buffer_http_cache";
}

CacheInfo RingBufferHttpCache::cacheInfo() const {
  CacheInfo info;
  info.name_ = name();
  return info;
}

class RingBufferHttpCacheFactory : public HttpCacheFactory {
public:
  // UntypedFactory
  std::string name() const override { return std::string{RingBufferHttpCache::name()}; }

  // TypedFactory: the empty config whose descriptor name is matched against the
  // filter's typed_config type_url to select this factory.
  ProtobufTypes::MessagePtr createEmptyConfigProto() override {
    return std::make_unique<ConfigProto>();
  }

  // HttpCacheFactory: build a fresh cache per filter config (called once per
  // config; the returned CacheSessions is shared across workers by the filter).
  // CacheSessions::create wraps our storage backend with the generic coalescing
  // layer, so request coalescing comes for free.
  absl::StatusOr<std::shared_ptr<CacheSessions>>
  getCache(const envoy::extensions::filters::http::cache_v2::v3::CacheV2Config& filter_config,
           Server::Configuration::FactoryContext& context) override {
    ConfigProto config;
    RETURN_IF_NOT_OK(MessageUtil::unpackTo(filter_config.typed_config(), config));
    return CacheSessions::create(context, std::make_unique<RingBufferHttpCache>(config));
  }
};

static Registry::RegisterFactory<RingBufferHttpCacheFactory, HttpCacheFactory> register_;

} // namespace RingBufferHttpCache
} // namespace CacheV2
} // namespace HttpFilters
} // namespace Extensions
} // namespace Envoy
