# Decisions to defend

| Choice | Why it fits | Cost and alternative |
|---|---|---|
| Hash map plus owning list | Stable iterators and exact O(1) average recency | Duplicate keys and pointer chasing. Intrusive links save space but complicate lifetime |
| Tree priority queue | Delete by known timestamp and key. One event per TTL | Allocation and comparisons. A vector heap with a position map improves locality |
| Global gate | One ordering for TTL, MSET, LRU and persistence | Long sync blocks GET. Sharding changes capacity semantics |
| Nonblocking poll plus workers | One worker can handle many idle connections | O(connections) scans. IOCP and epoll need distinct implementations |
| Result batches | Deterministic replay including evictions | APPEND logs entire resulting value. Delta logs could reduce amplification |
| Synchronous rewrite | No concurrent delta merge and a simple restart rule | Long pause and extra disk space |
| Estimated charge | Repeatable admission behavior across platforms | RSS can exceed budget. A counting allocator would cover more allocations |
| RESP2 subset | Byte lengths allow spaces, NUL and pipelines | Some client initialization commands fail |

For a design interview, begin with the invariant at stake. For example, partitioning only the map leaves list splice shared. Partitioning the list as well permits a hot partition to evict while another has unused space. Decide which externally visible guarantee can change before proposing the optimization.
