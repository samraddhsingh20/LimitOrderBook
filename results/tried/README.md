# Tried for ten clients at once

Ten clients send 50 orders each at the same moment, every 5 ms, to one gateway thread. These are
the ideas that were measured for that load, on GitHub's ARM servers with 4 CPUs. Each file holds the
raw lines of `gateway_latency`, by server, with the name of the variant in front. The versions
compared ran in turn on the same server, 3 to 9 times each.

The changes are to the first variant in each file, for the middle server. "Client" is the round trip
that the client sees.

| File | Variants | Result | Kept? |
|---|---|---|---|
| `shared-turn-limit.txt` | `old`: no limit. `L64` to `L170`: at most that many orders in a turn, for all clients together | `L96`: client p99 from 138 to 202 µs | No. The limit is now for each client |
| `sending-fills-at-once.txt` | `v0`: answer at the end of the turn. `v1`: one client at a time, and send every fill at once. `v2`: read ahead, and send every fill at once. `v3`: answer each client when its orders are done, and hold back the other fills | Client p50 and p99: `v1` +26% and +79%, `v2` +18% and +65%, `v3` -21% and -4% | `v3` |
| `answering-each-client.txt` | `a`: answer at the end of the turn. `b`: the finished form of `v3`, in every load | Client p50 18 to 23% lower with ten clients. The other loads stay the same | `b` |
| `two-gateways.txt` | `base`: `b`. `one` and `two`: the code of the branch `two-gateways`, with one and two gateway threads | `two`: client p50 -2% and p99 -9% with ten clients. In the other loads, p99 up to 56% higher | No |
| `reading-ahead-clients.txt` | `base`: read every client while the engine works. `L0` to `L3`: stop when that many clients are unanswered. `idle`: use the wait to send fills | `L0`: an order's own answer inside the server p99 from 16 to 6 µs, but client p50 +9% and p99 +11% | No |
| `reading-ahead-orders.txt` | `C4` to `C40`: read the next client when that many orders are unanswered | Between the two above. `C32`: own answer p99 from 15 to 10 µs, client p50 and p99 +3% | No |

The last two make the figure inside the server look better by leaving orders in the kernel for longer,
where that clock does not look. The clients wait longer, so the server reads ahead.

In `two-gateways.txt`, "execution" leaves out all fills. In the last two files it covers a client's
own orders, and "others' fills" is separate. In the first three, "execution" is both together.
The second gateway thread had to share a CPU with the operating system, which explains part of its
tail, but not why the median hardly moved.
