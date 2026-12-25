# book_bench results

| Prices | Book | Median ns/request | Requests/s (M) | CV | Speed-up vs MapBook |
|---|---|---:|---:|---:|---:|
| narrow | MapBook | 123.7 | 8.1 | 15.8% | 1.00x |
| narrow | FlatBook | 72.0 | 13.9 | 6.7% | 1.72x |
| wide | MapBook | 143.2 | 7.0 | 8.5% | 1.00x |
| wide | FlatBook | 71.0 | 14.1 | 8.8% | 2.02x |

- Machine: 13th Gen Intel(R) Core(TM) i5-13450HX, 16 logical CPUs @ 2611 MHz; caches: L1d 48 KiB, L1i 32 KiB, L2 1280 KiB, L3 20480 KiB
- OS: Windows 11; build: release
- Method: 10 repetitions, 1,000,000 requests each, median reported. Not core-pinned; frequency scaling not disabled. Throughput only, no percentiles.
