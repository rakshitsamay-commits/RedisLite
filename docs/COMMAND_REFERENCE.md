# Commands and RESP2

Commands are ASCII case-insensitive. Keys and values are case-sensitive byte strings, including empty strings. Numeric input is signed decimal int64 parsed with from_chars, with no plus, whitespace or trailing text. Leading zeros are accepted. Command errors return -ERR and keep the connection open. A protocol error returns -ERR and closes it. Incomplete input waits for more bytes until disconnect or inactivity timeout.

| Syntax | Result and effect |
|---|---|
| SET k v | OK. Replace, clear TTL, promote |
| GET k | Bulk value or null. Count hit/miss and promote hits |
| DEL k | 1 removed, 0 missing |
| EXISTS k | 1 present or 0 missing, no promotion |
| INCR k / DECR k | Integer result, missing starts at zero. Reject nonnumeric or overflow. Keep existing TTL |
| APPEND k v | Append bytes to existing or empty string. Return byte length, keep TTL |
| MGET k ... | At least one key. Ordered array with nulls, count and promote per occurrence |
| MSET k v ... | At least one pair. Atomic replacement, final occurrence wins. Clear each TTL. Last pair most recent. OK |
| EXPIRE k s | 1 if present, 0 missing. Nonpositive deletes immediately. Positive replaces deadline. Reject deadline overflow |
| TTL k | Whole seconds rounded down, possibly 0. Missing -2, persistent -1 |
| PERSIST k | 1 if deadline removed, else 0 |
| DBSIZE | Current live count |
| FLUSHALL | Clear all keys and deadlines, keep counters. OK |
| PING | PONG |
| INFO | Bulk CRLF-separated name:value statistics |
| REWRITEAOF | Local extension. Synchronous log replacement, OK or error if disabled |
| QUIT | OK then close. Later pipelined commands are discarded |

Successful stored writes including TTL edits promote the key. Under LRU, protect the entire write set and evict older other keys until both limits fit. Under noeviction reject excess. Rejected capacity writes leave the prior values intact. Expiration is evaluated at command start under the database lock.

## Framing

One request is a nonempty array of at most 1024 non-null bulk strings. Counts and lengths use unsigned ASCII digits. A signed length, even -0, is a framing error. Each marker line and bulk payload ends with CRLF. Example with escapes shown literally:

```text
*3\r\n$3\r\nSET\r\n$1\r\nk\r\n$3\r\na b\r\n
+OK\r\n
*2\r\n$3\r\nGET\r\n$1\r\nk\r\n
$3\r\na b\r\n
```

Responses use +simple, -error, :integer, $bulk, $-1 null or *array. Limits are 1 MiB per encoded request, 1 MiB stored value and 8 MiB per encoded MGET reply. An oversized MGET returns an error without changing recency or hit/miss counts. An enabled journal rejects a change batch exceeding 128 MiB, including evicted key names, before appending it. Inline commands, RESP3 negotiation, AUTH, SELECT, COMMAND, Redis option flags and MULTI are unsupported. The bundled CLI converts whitespace and double-quoted fields using std::quoted. Its display is human-readable and cannot distinguish a literal "(nil)" from a missing value.

INFO reports completed commands before the current INFO, including command errors. It excludes malformed frames. commands_per_second is the lifetime average. avg_us covers lock wait and execution through reply construction, excluding queueing, parsing, transmission and most client costs. hit_ratio is hits divided by GET/MGET probes, zero before any probes. expired counts removals during the current serving session. active_expired is the subset removed by background maintenance. replay_expired counts expired row versions removed while reconstructing the database, which can include multiple historical versions of one key. periodic_flushes counts completed maintenance flush calls in periodic mode, including calls with no pending data.
