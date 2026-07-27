# Go sample — build, dependencies, usage

See the [top-level README](../README.md) for what the clients do and the config schema.

## Dependencies

- Go 1.23+ (developed with 1.26).
- One module dependency: [`github.com/quickfixgo/quickfix`](https://github.com/quickfixgo/quickfix);
  everything else is the standard library. The build uses an in-memory store and a
  custom logger, so **no cgo and no SQLite/Mongo drivers** are compiled.

## Build

```sh
go build -o bin/ ./cmd/...      # -> bin/md, bin/oe, bin/dc
```

The first build fetches the one dependency from the module proxy.

## Usage

Point `--config` at the shared config at the repo root (`cp ../config.example.json ../config.json`).

```sh
# market data — subscribe + print the book ([SNAP])
./bin/md --config ../config.json

# order entry — marshal a market order (no network)
./bin/oe --config ../config.json --symbol BASE/QUOTE --side buy --qty 5
# order entry — transmit live
./bin/oe --config ../config.json --symbol BASE/QUOTE --side buy --qty 5 --send

# drop copy — log received reports ([COPY])
./bin/dc --config ../config.json
```

`oe` flags: `--symbol`, `--side buy|sell`, `--qty`, `--clordid` (optional,
auto-generated), `--send` (transmit; otherwise marshal-only). Ctrl-C stops md/dc
cleanly.
