# Selini FIX sample clients

Reference client implementations of the **Selini Capital FZE FIX API v1.5**
(FIX 4.4 over TCP), provided in three languages. Each implementation ships the
same three clients, with identical behavior and log output:

| Client | Purpose |
| ------ | ------- |
| **md** | Market data — log on, subscribe to a symbol, print the order book. Read-only. |
| **oe** | Order entry — build a market `NewOrderSingle (35=D)`; marshal-only by default, or transmit with `--send`. |
| **dc** | Drop copy — log on and log received Execution Reports (`35=8`) and Trade Capture Reports (`35=AE`). Read-only. |

## Implementations

| Language | Directory | FIX engine | Build & usage |
| -------- | --------- | ---------- | ------------- |
| C++      | [`cpp/`](cpp/)       | [hffix](https://github.com/jamesdbrock/hffix) (header-only) | [cpp/usage.md](cpp/usage.md) |
| Go       | [`go/`](go/)         | [quickfix](https://github.com/quickfixgo/quickfix)          | [go/usage.md](go/usage.md) |
| Python   | [`python/`](python/) | [quickfix-py](https://pypi.org/project/quickfix-py/)        | [python/usage.md](python/usage.md) |

All three emit one ordered stream of tagged lines on stdout: `[INFO]` lifecycle,
`[SEND]`/`[RECV]` raw FIX frames (the SOH delimiter shown as `|`), `[SNAP]` decoded
book (md), `[COPY]` decoded drop copy (dc), and `[ERROR]`.

## Configuration

All clients read one shared JSON config and take `--config PATH`. Copy the example
at the repo root and fill in every field (credentials included):

```sh
cp config.example.json config.json
```

Shared keys live at the root — `host` and `sender` (the same across every session)
plus `secret` (`api_key`, `hmac_secret`). Each session then has its own object with
a `port` and `target` (CompID), and optionally its own `host` overriding the root:

```json
{
  "host": "fix-tky.selinicapital.ae",
  "sender": "CLIENTNNN",
  "secret": { "api_key": "...", "hmac_secret": "..." },
  "md":       { "port": "9001", "target": "SELINIMD", "symbol": "BASE/QUOTE", "depth": 5 },
  "oe":       { "port": "9001", "target": "SELINIOM" },
  "dropcopy": { "host": "dropcopy-tky.selinicapital.ae", "port": "9080", "target": "SELINIDC" }
}
```

Per spec v1.5, MD and OE share one endpoint and drop copy has its own; the DNS
names, ports, and CompIDs for your account are provided by Selini during
onboarding. Symbols are formatted `BASE/QUOTE`. `depth` (md) is 0=full
book, 1=top, or 2–7 best-N tiers (max 7). `config.json` holds secrets — keep it
out of version control.

## Logon / auth

Every client signs the FIX Logon the same way (spec v1.5): HMAC-SHA256 over
`SendingTime <SOH> MsgSeqNum <SOH> SenderCompID <SOH> TargetCompID`, URL-safe
base64, sent as `RawData(96)` with the API key in `Password(554)`.

See each language's `usage.md` for build, dependencies, and run commands.
