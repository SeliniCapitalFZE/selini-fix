# Python sample — setup, dependencies, usage

See the [top-level README](../README.md) for what the clients do and the config schema.

## Dependencies

- Python 3.11–3.14.
- One package: [`quickfix-py`](https://pypi.org/project/quickfix-py/) (imported as
  `quickfix`), which installs from a **prebuilt wheel** on those versions — no C++
  compiler or system headers needed. Everything else is the standard library.

## Setup

```sh
cd python                      # this directory
python3 -m venv .venv
source .venv/bin/activate
pip install --upgrade pip
pip install -r requirements.txt
```

> On a Python/platform with no prebuilt `quickfix-py` wheel, install the source
> package instead (`pip install quickfix`, also imported as `quickfix`); that build
> needs a C++ toolchain and Python dev headers (`build-essential`/`python3-dev` or
> `gcc-c++`/`python3-devel`).

## Usage

Point `--config` at the shared config at the repo root (`cp ../config.example.json ../config.json`).
With the venv activated (or prefix each command with `.venv/bin/python`):

```sh
# market data — subscribe + print the book ([SNAP])
python md.py --config ../config.json

# order entry — marshal a market order (no network)
python oe.py --config ../config.json --symbol BASE/QUOTE --side buy --qty 5
# order entry — transmit live
python oe.py --config ../config.json --symbol BASE/QUOTE --side buy --qty 5 --send

# drop copy — log received reports ([COPY])
python dc.py --config ../config.json
```

`oe` flags: `--symbol`, `--side buy|sell`, `--qty`, `--clordid` (optional,
auto-generated), `--send` (transmit; otherwise marshal-only). Ctrl-C stops md/dc
cleanly.
