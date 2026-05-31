# Rozprava k řešení - Envoy ring-buffer cache + request coalescing

## 0. Co zadání chtělo a co jsem dodal

Zadání mělo dvě hlavní části: (1) jednoduchou RAM-only ring-buffer cache HTTP
odpovědí a (2) request coalescing proti thundering-herd problému. Důležitý
detail byl, že coalesced requesty nemají čekat na dokončení celé odpovědi, ale
mají dostávat data průběžně, aby se nespouštěly Envoy idle timery.

Výsledkem je nový `cache_v2` storage backend
`envoy.extensions.http.cache_v2.ring_buffer_http_cache`. Tělo odpovědi ukládá do
per-object ring bufferu, hlavičky a trailery drží mimo ring jako Envoy header map
objekty. Request coalescing a většinu HTTP cache semantiky přebírám z existující
vrstvy `CacheSessions`.

Nejdůležitější vlastnost aktuální verze: ring buffer se během in-flight insertu
opravdu chová jako rolling window. Pokud je odpověď menší nebo rovná velikosti
ringu, po dokončení se commitne do cache pro budoucí lookupy. Pokud je odpověď
větší než ring, současným requestům dál proteče, ale po dokončení se neuloží jako
cache hit pro další requesty.

## 1. Hlavní návrhové rozhodnutí: cache_v2 místo vlastního coalescingu

Začal jsem implementací blíž k původnímu v1 cache filtru, ale při čtení Envoy
kódu jsem narazil na zásadní problém: v1 cesta sama o sobě neřeší request
coalescing. Každý souběžný miss by šel na origin zvlášť, což je přesně thundering
herd, který má zadání odstranit.

Proto jsem přešel na `cache_v2`. Ten má generickou session vrstvu
`CacheSessions`, která drží in-flight entry, followery/subscribery a umí sdílet
jediný upstream fill mezi více downstream requesty. Moje implementace tedy
nepíše celý coalescing framework znovu, ale dodává storage backend přes rozhraní
`HttpCache`.

Toto je podle mě nejrozumnější kompromis: řešení je menší, používá existující
Envoy architekturu a zaměřuje se na část, kterou zadání opravdu chtělo dodat -
RAM-only ring-buffer storage backend.

## 2. Ring buffer, LRU a drobná odbočka mimo zadání

Tady jsem původně šel trochu špatným směrem. Začal jsem víc přemýšlet jako nad
produkční RAM cache: globální memory budget, O(1) LRU eviction, recency list,
účtování paměti podle entry atd. To je v reálné CDN/cache vrstvě často užitečnější
než čistý FIFO/ring model, protože nechci vyhazovat populární objekty jen kvůli
tomu, že byly zapsané dřív.

Problém je, že to není úplně duch zadání. Zadání explicitně mluví o jednoduché
ring-buffer RAM-only cache a konfigurovatelné velikosti každého ring bufferu.
Proto jsem LRU nechal jen jako doplňkový bezpečnostní limit nad dokončenými
entries (`max_cache_size_bytes`), ne jako hlavní mechanismus cachování těla.
Hlavní datová struktura pro response body je per-object ring buffer.

Aktuální model je tedy:

- každý cacheovaný objekt má vlastní ring buffer s konfigurovatelnou kapacitou,
- během insertu se do ringu zapisuje průběžně a ring se může přetočit,
- followeři čtou dostupné rozsahy z právě plněného ringu,
- dokončený objekt se uloží pro budoucí hit jen pokud celé tělo stále leží v
  ringu,
- větší odpověď projde současným requestům, ale cache ji po dokončení opustí
  (`onInsertAbandoned`) a další request jde znovu na upstream,
- LRU řeší pouze to, které dokončené a uložené entries vyhodit při překročení
  globálního budgetu.

Tím se řešení vrací blíž k zadání. LRU zůstává praktický doplněk, ale není to
hlavní odpověď na úlohu.

## 3. Jak funguje insert a coalescing

`insert()` dostane už načtené response headers a `HttpSource`, ze kterého si
backend postupně tahá tělo. O to se stará `InsertContext`, malý self-owned objekt,
který žije přes více asynchronních callbacků:

- přečte další chunk z upstream source,
- zapíše ho do ring bufferu,
- zavolá `onBodyInserted(range, end_stream)`,
- tím `CacheSessions` probudí followery, kteří na daný rozsah čekají.

To je klíčové pro požadavek "data as soon as available". Integrační test posílá
tři paralelní requesty na stejný uncached objekt, upstream pošle první chunk bez
`end_stream`, a test ověřuje, že všechny tři downstreamy tento chunk dostanou
ještě před dokončením upstream odpovědi.

Klíč cache tvoří existující `CacheHeadersUtils::makeKey(...)` v cache_v2 vrstvě.
Ten obsahuje mimo jiné cluster, Host/authority a path, takže splňuje požadavek,
že cache key musí obsahovat Host a URL.

## 4. Co se děje u odpovědí větších než ring

Tohle považuju za důležitý designový trade-off. Mohly by existovat tři varianty:

1. velké odpovědi rovnou odmítnout a resetnout insert,
2. držet jen posledních N bytů a tvářit se, že je to normální cache hit,
3. použít ring jako in-flight rolling window, ale velký objekt po dokončení
   necommitnout.

Zvolil jsem třetí variantu. První varianta je špatná pro uživatele, protože cache
limit by mohl rozbít normální HTTP provoz. Druhá varianta je nebezpečná jako
hotová cache entry, protože budoucí lookup typicky očekává možnost číst od
offsetu 0. Pokud už ring zahodil začátek těla, nejde z toho bez další logiky
udělat validní kompletní HTTP odpověď.

Proto oversized response:

- během aktivního coalescingu normálně teče přes ring,
- pokud některý follower stihne číst dostupná data, dostává je průběžně,
- po dokončení se entry neuloží do backend mapy,
- session dostane signál `onInsertAbandoned()`, takže další stejný request není
  obsloužen jako cache hit.

Test `OversizedResponsePassesThroughAndIsNotCached` ověřuje, že 10B odpověď s
8B ringem projde klientovi celá, ale následný request jde znovu na upstream.

## 5. Limity současného řešení

Největší limit je práce s pomalými followery. Backend už umí poznat, že požadovaný
range byl v ringu přepsán, a `CacheReader` v takovém případě vrací `Reset`.
Jenže současný kontrakt `CacheSessionsImpl` neumí elegantně resetnout pouze
jednoho pomalého followera. `Reset` z cache readeru se bere jako cache error a
může shodit celou session.

Produkční verze by proto potřebovala hlubší změnu session vrstvy:

- model dostupnosti by musel mít nejen "body available until offset X", ale i
  "oldest available offset",
- každý subscriber by musel mít vlastní read offset,
- pokud follower spadne za tail ringu, resetnul by se pouze on,
- upstream read by měl být napojený na watermark/backpressure podle nejpomalejší
  důležité downstream větve.

Tohle už je nad rámec jednoduchého storage backendu a zasahuje do frameworku
`CacheSessions`, ne jen do cache extension.

## 6. Watermarking a proč je složitý

Watermark buffers v Envoyi slouží k backpressure: když buffer překročí high
watermark, zdroj dat by měl přestat nebo zpomalit čtení/zápis; při návratu pod
low watermark může pokračovat. Chrání to paměť a brání tomu, aby rychlý upstream
nekontrolovaně plnil buffery pomalému downstreamu.

U request coalescingu je to těžší než u jednoho streamu, protože jeden upstream
response fan-outuje do více downstream requestů. Pro HTTP/1 může jeden pomalý
downstream blokovat spojení jednodušším způsobem, u HTTP/2 a HTTP/3 existuje
per-stream i connection-level flow control. Správné řešení by muselo sledovat
stav každého followera, promítnout ho do rozhodování, kolik dat tahat z upstreamu,
a zároveň neblokovat rychlé followery víc, než je nutné.

Současné řešení watermarking plně neřeší. Pro účely úlohy spoléhá na existující
Envoy streaming cestu a na omezenou velikost ringu. V produkci bych doplnil
explicitní per-follower stav a napojení na `onAboveWriteBufferHighWatermark` /
`onBelowWriteBufferLowWatermark`.

## 7. Performance, udržitelnost a bezpečnost

Performance:

- lookup/insert/evict nad indexem jsou O(1),
- ring read/write je O(n) podle velikosti chunku,
- coalescing posílá data followerům průběžně, ne až po celé odpovědi,
- nevýhodou je kopírování přes `Buffer::toString()` při zápisu do ringu.

Udržitelnost:

- backend drží jednoduchou odpovědnost: bytes in ring, headers/trailers mimo ring,
- HTTP cache semantika jako range requesty, validace a coalescing zůstává ve
  frameworku,
- per-entry `shared_ptr` chrání čtenáře před use-after-free při eviction.

Bezpečnost:

- cache je RAM-only, bez persistence,
- vlastní binární serializace není potřeba,
- velikosti jsou omezené konfigurací,
- nedokončené nebo oversized odpovědi se necommitují jako validní budoucí cache
  hit.

## 8. Co by šlo zlepšit v produkční verzi

- Shardovat cache index místo jednoho globálního mutexu.
- Neprealokovat celý ring pro malé objekty, ale použít pool/areny nebo dynamicky
  rostoucí segmenty.
- Přidat detailní statistiky: hit/miss, abandoned inserts, overwritten ranges,
  follower resets, velikost entries.
- Dopsat širší testovací matici: trailery u oversized odpovědí, disconnect
  followera během streamu, pomalý follower, HTTP/2 flow control.
- Zvážit bohatší eviction politiku. LRU může být pro reálný provoz lepší než
  čistý ring/FIFO přístup, ale v této úloze jsem ho záměrně nechal jen jako
  doplněk, aby hlavní řešení odpovídalo ring-buffer zadání.

## 9. Časová náročnost

- Pochopení Envoye a rozjetí buildu/prostředí: přibližně 5-8 h.
- Studium cache filtru, cache_v2, `CacheSessions` a kontraktů: přibližně 10-15 h.
- Návrh a implementace: přibližně 15-20 h.
- Debug, build, testy a iterace: přibližně 4-6 h.
- Write-up: přibližně 1-2 h.

## 10. Shrnutí

Řešení není produkční CDN cache, ale podle mě splňuje jádro zadání: RAM-only
ring-buffer backend, cache key obsahující Host + URL, request coalescing a
průběžné doručování dat followerům. LRU část beru jako praktický, ale sekundární
doplněk. Původně jsem se k ní nechal trochu stáhnout, protože by pro reálný
large-scale cache systém dávala smysl, ale finální implementace staví hlavní
chování kolem ring bufferu a oversized odpovědi raději nechá projít bez uložení.

---

# Discussion of the solution - Envoy ring-buffer cache + request coalescing

## 0. What the assignment asked for and what I delivered

The assignment had two main parts: (1) a simple RAM-only ring-buffer cache for
HTTP responses and (2) request coalescing to address the thundering-herd problem.
An important detail was that coalesced requests should not wait for the full
response to complete. They should receive data progressively, so Envoy idle
timers are not triggered.

The result is a new `cache_v2` storage backend:
`envoy.extensions.http.cache_v2.ring_buffer_http_cache`. The response body is
stored in a per-object ring buffer, while headers and trailers are stored outside
the ring as Envoy header map objects. Request coalescing and most HTTP cache
semantics are delegated to the existing `CacheSessions` layer.

The most important property of the current version is that the ring buffer
really behaves as a rolling window during an in-flight insert. If the response is
smaller than or equal to the ring size, it is committed to the cache when the
insert completes. If the response is larger than the ring, it still streams to
the current requests, but it is not stored as a future cache hit.

## 1. Main design decision: cache_v2 instead of custom coalescing

I initially started closer to the original v1 cache filter, but while reading the
Envoy code I found a fundamental issue: the v1 path does not solve request
coalescing by itself. Every concurrent miss would go to the origin separately,
which is exactly the thundering-herd behavior the assignment asks to eliminate.

For that reason I moved to `cache_v2`. It has a generic session layer,
`CacheSessions`, which keeps in-flight entries, followers/subscribers, and can
share a single upstream fill across multiple downstream requests. My
implementation therefore does not reimplement the whole coalescing framework. It
only provides a storage backend through the `HttpCache` interface.

I consider this the most reasonable compromise: the solution is smaller, uses
existing Envoy architecture, and focuses on the part the assignment actually
asked me to deliver - a RAM-only ring-buffer storage backend.

## 2. Ring buffer, LRU, and a small detour away from the assignment

This is where I originally went slightly in the wrong direction. I started to
think more like I was building a production RAM cache: global memory budget, O(1)
LRU eviction, a recency list, memory accounting per entry, and so on. In a real
CDN/cache layer, this is often more useful than a pure FIFO/ring model, because
popular objects should not be evicted only because they were written earlier.

The problem is that this is not exactly the spirit of the assignment. The
assignment explicitly asks for a simple ring-buffer RAM-only cache and a
configurable size for each ring buffer. Therefore I kept LRU only as an
additional safety limit over completed entries (`max_cache_size_bytes`), not as
the main mechanism for caching response bodies. The main data structure for
response bodies is the per-object ring buffer.

The current model is:

- each cached object has its own ring buffer with configurable capacity,
- during insert, bytes are written progressively and the ring may wrap around,
- followers read available ranges from the ring while it is being filled,
- a completed object is stored as a future hit only if the whole body is still in
  the ring,
- a larger response is streamed to current requests, but the cache abandons it
  after completion (`onInsertAbandoned`) and the next request goes upstream again,
- LRU only decides which completed and stored entries to evict when the global
  budget is exceeded.

This brings the solution back closer to the assignment. LRU remains a practical
addition, but it is not the main answer to the task.

## 3. How insert and coalescing work

`insert()` receives already-read response headers and an `HttpSource` from which
the backend progressively pulls the response body. This is handled by
`InsertContext`, a small self-owned object that lives across multiple asynchronous
callbacks:

- it reads the next chunk from the upstream source,
- writes it into the ring buffer,
- calls `onBodyInserted(range, end_stream)`,
- this wakes up followers in `CacheSessions` that are waiting for that range.

This is the key part for the "data as soon as available" requirement. The
integration test sends three parallel requests for the same uncached object, the
upstream sends the first chunk without `end_stream`, and the test verifies that
all three downstreams receive that chunk before the upstream response is
complete.

The cache key is created by the existing `CacheHeadersUtils::makeKey(...)` in the
cache_v2 layer. It includes, among other fields, the cluster, Host/authority, and
path, so it satisfies the requirement that the cache key must contain Host and
URL.

## 4. What happens for responses larger than the ring

I consider this an important design trade-off. There were three possible
variants:

1. reject large responses immediately and reset the insert,
2. keep only the last N bytes and pretend this is a normal cache hit,
3. use the ring as an in-flight rolling window, but do not commit a large object
   after completion.

I chose the third variant. The first variant is bad for users, because a cache
limit could break otherwise normal HTTP traffic. The second variant is dangerous
as a completed cache entry, because a future lookup typically expects to read
from offset 0. If the ring has already dropped the beginning of the body, it
cannot represent a valid complete HTTP response without additional logic.

Therefore an oversized response:

- normally flows through the ring during active coalescing,
- followers that read the available data in time receive it progressively,
- the entry is not stored in the backend map after completion,
- the session receives `onInsertAbandoned()`, so the next identical request is
  not served as a cache hit.

The test `OversizedResponsePassesThroughAndIsNotCached` verifies that a 10 byte
response with an 8 byte ring is fully delivered to the client, but the following
request goes upstream again.

## 5. Limits of the current solution

The biggest limitation is handling slow followers. The backend can already detect
that a requested range was overwritten in the ring, and `CacheReader` returns
`Reset` in that case. However, the current `CacheSessionsImpl` contract cannot
cleanly reset only one slow follower. A `Reset` from the cache reader is treated
as a cache error and may tear down the whole session.

A production version would therefore need a deeper change in the session layer:

- the availability model would need not only "body available until offset X", but
  also "oldest available offset",
- each subscriber would need its own read offset,
- if a follower fell behind the tail of the ring, only that follower should be
  reset,
- upstream reads should be tied to watermark/backpressure state based on the
  slowest important downstream branch.

This is beyond a simple storage backend and would require changes in the
`CacheSessions` framework, not only in the cache extension.

## 6. Watermarking and why it is difficult

Watermark buffers in Envoy are used for backpressure. When a buffer crosses the
high watermark, the data source should stop or slow down reading/writing. When it
falls below the low watermark, it can continue. This protects memory and prevents
a fast upstream from filling buffers without bound for a slow downstream.

With request coalescing this is harder than with a single stream, because one
upstream response fans out to multiple downstream requests. For HTTP/1, one slow
downstream can block a connection in a simpler way. For HTTP/2 and HTTP/3, there
is both per-stream and connection-level flow control. A correct solution would
need to track each follower, feed that state into decisions about how much data
to pull from upstream, and avoid blocking fast followers more than necessary.

The current solution does not fully implement watermarking. For the purposes of
the assignment it relies on the existing Envoy streaming path and the bounded
ring size. In production I would add explicit per-follower state and connect it
to `onAboveWriteBufferHighWatermark` / `onBelowWriteBufferLowWatermark`.

## 7. Performance, maintainability, and security

Performance:

- lookup/insert/evict over the index are O(1),
- ring read/write is O(n) in the chunk size,
- coalescing sends data to followers progressively, not only after the full
  response is available,
- the downside is copying through `Buffer::toString()` when writing into the
  ring.

Maintainability:

- the backend has a simple responsibility: bytes in the ring, headers/trailers
  outside the ring,
- HTTP cache semantics such as range requests, validation, and coalescing remain
  in the framework,
- per-entry `shared_ptr` ownership protects readers from use-after-free during
  eviction.

Security:

- the cache is RAM-only, with no persistence,
- no custom binary serialization is needed,
- sizes are bounded by configuration,
- incomplete or oversized responses are not committed as valid future cache hits.

## 8. What I would improve in a production version

- Shard the cache index instead of using one global mutex.
- Avoid preallocating the full ring for small objects, using pools/arenas or
  dynamically growing segments instead.
- Add detailed statistics: hits/misses, abandoned inserts, overwritten ranges,
  follower resets, entry sizes.
- Add a wider test matrix: trailers for oversized responses, follower disconnect
  during streaming, slow follower behavior, HTTP/2 flow control.
- Consider a richer eviction policy. LRU can be better for real production
  traffic than a pure ring/FIFO approach, but in this assignment I intentionally
  kept it as an addition so that the main solution stays aligned with the
  ring-buffer requirement.

## 9. Time spent

- Understanding Envoy and getting the build/environment running: around 5-8 h.
- Studying the cache filter, cache_v2, `CacheSessions`, and contracts: around
  10-15 h.
- Design and implementation: around 15-20 h.
- Debugging, builds, tests, and iterations: around 4-6 h.
- Write-up: around 1-2 h.

## 10. Summary

This is not a production CDN cache, but I believe it satisfies the core of the
assignment: a RAM-only ring-buffer backend, a cache key containing Host + URL,
request coalescing, and progressive delivery of body data to followers. I treat
the LRU part as a practical but secondary addition. I originally leaned toward it
a bit too much because it makes sense for a real large-scale cache system, but
the final implementation builds the main behavior around the ring buffer and
lets oversized responses pass through without being stored.
