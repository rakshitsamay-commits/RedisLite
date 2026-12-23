# Recovery model

```mermaid
flowchart TD
 A[Validate and choose victims] --> B[Encode atomic batch]
 B --> C[Append and optionally sync]
 C -->|success| D[Apply changes and reply]
 C -->|failure| E[Fail closed]
 F[Start and lock directory] --> G[Scan store.aof]
 G -->|valid| H[Apply batch in order]
 H -->|sweep through replay start| G
 G -->|short final record| I[Truncate to last valid offset]
 G -->|invalid full record| J[Refuse startup]
 G -->|EOF| K[Sweep expired keys]
 I --> K
 K --> L[Validate capacity and serve]
 M[REWRITEAOF under gate] --> N[Write live rows to temp and sync]
 N --> O[Replace main file and reopen]
 O --> G2[Continue appending]
```

The log is a private binary format. A 12-byte little-endian header contains uint32 payload length, its bitwise complement and FNV-1a 32-bit checksum of the payload. Payloads are capped at 128 MiB. Each change contains three length-prefixed byte strings with uint32 lengths. They encode a signed decimal deadline, key and value. -2 clears, -1 deletes, 0 stores indefinitely and positive values store Unix milliseconds. Checksums detect accidental corruption probabilistically. Never load untrusted files.

The log stores resulting values including changes from INCR and APPEND. MSET and eviction tombstones share one record. Replay ignores current LRU decisions and applies exactly those changes. Natural expiry has no tombstone. After each replayed batch, the engine removes deadlines due by replay start. Applying an expired row first ensures it still supersedes an older value. A final sweep uses current wall time before serving. This avoids retaining every historically expired key at once. Clock rollback across restarts can still restore expired data. Read promotions are volatile. Compaction emits least to most recent to reconstruct its snapshot order. Reducing limits below recovered usage rejects startup. Recovery can temporarily exceed the final memory budget for historical live rows, staging buffers and indexes. The log cap applies to a whole transaction. A large eviction set can exceed the cap even for a small request. That command returns an error before writing.

| Mode | Acknowledgement boundary |
|---|---|
| off | Memory only. Ignores any previous log |
| buffered | fwrite accepted bytes. CRT may still hold them |
| periodic | Same acknowledgement. Maintenance calls fflush every 20 ticks, roughly one second. OS cache can still lose data |
| durable | fflush followed by Windows _commit or POSIX fsync for every batch |

Clean shutdown requests durable sync in every enabled mode. Timers can slip under load. Sync failures can leave an uncertain commit. A fully written record may survive even without an acknowledgement. The database stops on detected journal failure. Preserve a copy before manual repair. No guarantee covers power loss, filesystem bugs, clock rollback or storage devices ignoring flushes.

The exclusive store.aof.lock handle prevents cooperating servers from writing the same directory. A stale lock filename alone has no effect. Under the gate, rewrite detaches a stale store.aof.tmp file or symbolic link, refuses a directory at that name, exclusively creates a fresh staging file, streams current rows, syncs it, closes both streams, replaces the main file via MoveFileEx with replace/write-through flags or POSIX rename plus directory fsync, then reopens. Recovery ignores a leftover temp file. This assumes a trusted local filesystem and atomic same-directory replacement. On Linux, durable startup also requests fsync on the containing directory. Creation of the directory itself is not synced in its parent. Windows uses the CRT for initial file creation. Never reuse a directory with another writer or manually edit a running log.
