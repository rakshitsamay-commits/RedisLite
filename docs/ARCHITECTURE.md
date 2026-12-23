# Architecture and invariants

Read include/database.hpp alongside src/database.cpp. Database owns the data and all indexes for its lifetime. Journal holds the directory lock. Server owns the pool, database and completion notification. A shared Peer outlives pending work and owns its Socket.

## One request

```mermaid
flowchart TD
 A[Ready descriptor] --> B[Peer service]
 B --> C{Pending reply?}
 C -->|yes| S[Nonblocking send]
 C -->|no| D[Receive or use saved bytes]
 D --> E{Parse frame}
 E -->|partial| F[Keep suffix for next read]
 E -->|invalid| G[Error then close]
 E -->|complete| H[Lock and sweep due keys]
 H --> I[Execute command and serialize]
 I --> J[Unlock and append reply]
 J -->|batch has room| E
 J --> S
 S -->|partial| K[Wait for writable]
 S -->|complete| L[Read again or close]
```

## Recency

```mermaid
flowchart LR
 H[Map entry] -->|iterator| B[List node B]
 A[Front A] <--> B
 B <--> C[Back C]
 B -->|GET B splices to front| M[Order B A C]
 M -->|SET D at capacity| V[Evict C]
 V --> N[Order D B A]
```

Each live key has exactly one node. The map stores a list iterator. Hash table rehash cannot invalidate that iterator. erase subtracts the charge, removes the optional deadline and list node, then erases the map entry. Expiry copies the key before destroying its tree node. Victims are copied into the batch before applying any changes.

## Expiry

```mermaid
flowchart TD
 X[EXPIRE] --> R[Remove previous deadline pair]
 R --> T[Insert absolute milliseconds and key]
 P[PERSIST or overwrite or delete] --> U[Erase old pair]
 C[Every command] --> S[Check minimum under gate]
 B[Maintenance every roughly 50 ms] --> S
 S --> Q{Deadline due?}
 Q -->|yes| D[Erase key from all indexes]
 D --> S
 Q -->|no| Z[Continue]
```

std::set implements an ordered priority queue with direct deletion by pair. Key breaks timestamp ties. A key can have at most one pending event. Updating a TTL replaces the old pair. This uses more pointer-heavy nodes than a binary heap but avoids obsolete entries. Absolute system time survives restarts. Elapsed-time measurements use steady_clock.
