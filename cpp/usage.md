# C++ sample — build, dependencies, usage

See the [top-level README](../README.md) for what the clients do and the config schema.

## Dependencies

- A C++17 compiler and OpenSSL development headers (links `libcrypto`, `pthread`).
- FIX encode/decode via [hffix](https://github.com/jamesdbrock/hffix) (BSD) and JSON
  config via [nlohmann/json](https://github.com/nlohmann/json) (MIT) — both header-only
  and vendored under `third_party/`. No other dependencies.

## Build

```sh
./build.sh          # -> build/md, build/oe, build/dc
```

Optimized release by default; `BUILD_TYPE=Debug ./build.sh` for a debug build.

## Usage

Point `--config` at the shared config at the repo root (`cp ../config.example.json ../config.json`).

```sh
# market data — subscribe + print the book ([SNAP])
./build/md --config ../config.json

# order entry — marshal a market order (no network)
./build/oe --config ../config.json --symbol BASE/QUOTE --side buy --qty 5
# order entry — transmit live
./build/oe --config ../config.json --symbol BASE/QUOTE --side buy --qty 5 --send

# drop copy — log received reports ([COPY])
./build/dc --config ../config.json
```

`oe` flags: `--symbol`, `--side buy|sell`, `--qty`, `--clordid` (optional,
auto-generated), `--send` (transmit; otherwise marshal-only). Ctrl-C stops md/dc
cleanly.
