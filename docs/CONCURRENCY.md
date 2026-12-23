# Concurrency contract

```mermaid
flowchart LR
 R[Single poll loop] -->|set busy| Q[Bounded job deque]
 Q -->|CV| A[Worker 1]
 Q -->|CV| B[Worker N]
 A --> D[Database gate]
 B --> D
 T[Maintenance] --> D
 A -->|publish idle| R
 B -->|publish idle| R
 Q -->|full| X[Disconnect overloaded peer]
```

The reactor owns the peer list. When busy is true it skips the peer. An idle peer has no mutating worker. Dispatch sets busy before enqueue. The queue mutex publishes the job. The worker publishes input, output, offsets and disconnect state through the atomic store of false. The worker clears busy and increments a completion generation under wakeMutex, then signals wake. The reactor snapshots the generation before scanning. When it omits busy peers and poll finds no events it can resume on the first generation change. shared_ptr controls lifetime, while the busy protocol controls field access.

Workers sleep on a predicate and release the queue mutex before running a job. Nonblocking socket calls do not hold the database lock. A job consumes at most one new 16 KiB read, 64 frames or an output threshold of 64 KiB checked before each next frame. A single large reply can exceed that threshold. Partial sends resume on writable events. One inflight job per connection preserves pipeline order. On overload a newly accepted excess connection closes or a peer whose submission fails is dropped. Slow clients can retain buffers until the progress timeout.

The linearization order is gate acquisition for normal commands. INCR reads, checks overflow, logs and writes inside one critical section. MSET is a single batch. GET changes LRU and statistics, making a reader lock insufficient. Connected clients and scheduler state are atomic. Database counters use the same mutex as their data. There is no nested queue/database lock cycle. The completion predicate and its updates share a mutex. The one-millisecond timeout also bounds how long the reactor waits before checking for new network activity. Scheduling can add delay.

SIGINT, SIGTERM, Windows SIGBREAK or a configured stop-file request end polling. The maintenance thread joins and queued tasks drain before the final sync. Idle connections close and partial pending replies are not guaranteed delivery. A client losing a reply cannot infer whether a command committed. An I/O failure marks the database failed and stops serving.

See benchmarks/locks.cpp for the simplified sharding experiment. A real striped implementation would need globally ordered multi-lock acquisition, per-stripe indexes and an explicit policy for ordering AOF records. Exact global LRU would recreate a shared write path.
