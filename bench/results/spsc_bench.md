# spsc_bench results

## Queue layouts (1 producer, 1 consumer, uint64 messages, 4096-slot ring)

| Layout | Median M msgs/s | Min | Max | vs padded + cached |
|---|---:|---:|---:|---:|
| padded + cached indices | 162.6 | 159.2 | 165.5 | 1.00x |
| padded, no cached indices | 85.1 | 84.9 | 85.9 | 0.52x |
| unpadded + cached indices | 33.4 | 30.4 | 34.1 | 0.21x |
| unpadded, no cached indices | 43.2 | 42.4 | 44.2 | 0.27x |

## Pipeline vs inline (1,000,000 requests, 1,476,607 events, FlatBook)

| Mode | Median M requests/s |
|---|---:|
| inline (1 thread, no queues) | 14.09 |
| pipeline (3 threads, 2 SPSC queues) | 6.41 |

- Machine: 13th Gen Intel(R) Core(TM) i5-13450HX
- Threads pinned to CPUs [2, 4, 6] (producer/gateway, consumer/engine, publisher)
- Method: 50,000,000 messages per queue run; 7 runs after 1 warm-up run; median, min and max reported. Throughput only, no latency percentiles.
