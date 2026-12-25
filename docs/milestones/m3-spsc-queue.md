# Milestone 3: lock-free SPSC queue and a three-thread pipeline

```
gateway thread --Request--> [SpscQueue] --> engine thread --Event--> [SpscQueue] --> publisher thread
                                            (FlatBook)                                (market data)
```

`include/tickforge/spsc_queue.hpp` is a bounded ring buffer for exactly one producer thread
and one consumer thread. `include/tickforge/pipeline.hpp` connects three stages with two
of them.

## Why single-producer / single-consumer

Each index has exactly one writer: the producer owns `tail`, the consumer owns `head`.
A single writer can publish a new value with a plain atomic store, so no compare-and-swap
loop is needed and there is no contention to retry on. That is the property Lamport (1983)
used to prove the two-index ring correct. Multi-producer queues (Michael & Scott, 1996)
need CAS on a shared index and pay for it under contention. The pipeline is designed so
every queue has one producer and one consumer, which keeps the cheap design valid.

## Memory ordering

```
producer (try_push)                        consumer (try_pop)
1. write slot[t]                           3. h = head            (own index: relaxed)
2. tail.store(t+1, release)  ----------->  4. tail.load(acquire) sees t+1
                                           5. read slot[h]
                                           6. head.store(h+1, release)
7. head.load(acquire) sees h+1  <---------
8. may overwrite slot[h]
```

* **(2) release → (4) acquire:** the slot write happens-before the slot read. Without it,
  the CPU or the compiler may make the new `tail` visible before the slot contents, and
  the consumer reads a stale or half-written message.
* **(6) release → (7) acquire:** the consumer's read happens-before the producer's
  overwrite, so a slot is never reused while it is still being read.
* **Own index relaxed:** each thread is the only writer of its own index, so it always
  sees its own latest value; no ordering is needed for that load.

### Why seq_cst is unnecessary

`memory_order_seq_cst` adds one **global** order over all seq_cst operations on all
variables, which every thread agrees on. That matters only when correctness depends on how
operations on **different** variables interleave, as in Dekker's algorithm ("I set my
flag, then read yours; if both of us read the old value, we both enter"). Release/acquire
cannot rule that out; seq_cst can.

Here every hand-off is one writer → one reader through **one** variable. Pairwise
happens-before (release/acquire) is exactly what is needed. The cost difference is real:
on x86 a seq_cst store compiles to `XCHG` (or `MOV` + `MFENCE`), which drains the store
buffer (tens of cycles), while a release store is a plain `MOV`, because x86 already
orders stores (TSO). On ARM, release/acquire compile to `STLR`/`LDAR`, cheaper than the full
barriers seq_cst needs.

### Why x86 hides ordering bugs, and how CI catches them

Because x86 is TSO, a queue with `relaxed` instead of `release` often still *works* on an
Intel laptop. The compiler is still allowed to reorder it, and ARM hardware will. So the
tests also run under **ThreadSanitizer** in CI (`-DTICKFORGE_SANITIZE=thread`): it tracks
happens-before relations in the C++ memory model itself, not the hardware's, and reports a
data race on the slot if either release/acquire pair is weakened.

## Layout: false sharing and cached indices

```
padded:    [ slots ptr | mask ]  [ tail | head_cache ]  [ head | tail_cache ]
             read-only line        producer's line         consumer's line
unpadded:  [ slots ptr | mask | tail | head_cache | head | tail_cache ]   one shared line
```

* **Padding:** the producer writes `tail` on every push; the consumer writes `head` on
  every pop. If both live on one 64-byte line, each write invalidates the other core's
  copy, and the line bounces between cores on every message even though the threads never
  touch the same variable. That is **false sharing**.
* **Cached indices:** the producer keeps a private copy of `head` and only reloads the
  shared one when the ring *looks* full; the consumer does the same with `tail` when it
  looks empty. In the common case each thread touches only its own line. (Same idea as
  rigtorp's SPSCQueue and the LMAX Disruptor's cached sequence.)
* `SpscQueue<T, kPad, kCacheIndices>` keeps both switches so each can be measured.
  A test checks the padded layout really spans three cache lines.

## Tests

* All four layouts: FIFO until full, then rejects; 100,000 random push/pop steps
  wrapping around an 8-slot ring; two threads moving 1,000,000 values through a 64-slot
  ring, checking every value arrives once and in order.
* 64-byte messages with the invariant `b == ~a`: a torn or stale read would break it.
* The pipeline (three threads) must produce **exactly** the same event stream as
  `run_inline` (one thread): same counts and the same order-sensitive checksum over every
  field of every event, with queue capacities 2, 64 and 16,384. Capacity 2 forces the
  stages to block on each other constantly.
* CI runs all of it under ThreadSanitizer, plus ASan/UBSan, on GCC and Clang.

## Results

`python bench/run_spsc_bench.py --binary <build>/bench/spsc_bench --cpus 2,4,6`
Intel Core i5-13450HX, Windows 11, GCC 16.2 `-O3`. Producer and consumer pinned to
logical CPUs 2 and 4 (different performance cores). 50,000,000 `uint64` messages through a
4,096-slot ring; 7 runs after a warm-up, median. The whole program was run **three
times**, because the spread between runs turned out to be larger than within one.

### Queue layouts (median M messages/s)

| Layout | Run 1 | Run 2 | Run 3 |
|---|---:|---:|---:|
| **padded + cached indices** (default) | **117.6** | **159.9** | **162.6** |
| padded, no cached indices | 57.0 | 59.2 | 85.1 |
| unpadded + cached indices | 45.3 | 64.9 | 33.4 |
| unpadded, no cached indices | 36.2 | 41.5 | 43.2 |

* **Robust result:** padded + cached indices is the fastest layout in every run, by
  **1.9x to 4.9x** over the other three.
* **Not robust:** the order of the three slower layouts changes from run to run. The
  unpadded layouts are the most erratic (33–65). A likely cause: the unpadded queue is
  only 8-byte aligned, so depending on where it lands, `tail` and `head` either share a
  cache line or straddle two. Its false sharing therefore depends on the address. That is
  a hypothesis; checking it needs the object's address logged per run, or `perf c2c` on
  Linux, which finds contended cache lines directly.
* Removing **either** optimisation costs 48–79% of the throughput. They are not additive:
  with the indices on one shared line, caching them helps little or not at all (in run 3
  the unpadded queue was even slower *with* caching), because the line bounces anyway.
* Within a run, min and max are close (a few percent); the variance is between process
  runs, probably from where the OS places memory and from turbo/thermal state.

### Pipeline vs one thread (M requests/s, 1,000,000 requests, 1,476,607 events)

| Mode | Run 2 | Run 3 |
|---|---:|---:|
| inline: one thread, no queues | 14.07 | 14.09 |
| pipeline: three threads, two SPSC queues | 6.43 | 6.41 |

**The pipeline is 2.2x *slower* than doing everything on one thread.** This is a run that
did not improve things, and the reason is instructive:

* In this benchmark the gateway does no parsing (requests are pre-built structs) and the
  publisher only updates a checksum. There is almost no work to take off the engine's core.
* What the pipeline adds is the cost of moving every request (32 bytes) and every event
  (40 bytes) between cores. Each transfer means a cache line leaving one core's L1/L2 and
  arriving in another's, plus the engine now has to *push* ~1.5 events per request.
* Pipelining pays off when the stages do real work: decoding a wire protocol
  (milestone 4), building market-data updates (milestone 6), logging. It also protects
  the engine's caches from that work, which matters for **latency** even when throughput
  does not improve. Milestone 5 measures per-request latency to test that.
* Obvious next steps, not done yet: pop in batches (one acquire load per batch instead of
  per message) and send one compact event per request instead of a separate ack.

(Run 1 of the pipeline was discarded: it timed the construction of two 64 MB FlatBooks
inside the measurement. Moving construction outside the timer roughly doubled the inline
number, from 7.72 to 14.07. The fix is in this commit.)
