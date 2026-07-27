#!/usr/bin/env python3
"""md - connect to Selini's FIX gateway, subscribe to a symbol, and print the
book. Read-only. Python port of the Go/C++ md client; config (incl. credentials)
from JSON, see config.example.json."""

import sys

import fixclient


def usage():
    sys.stderr.write(
        "Usage: md.py --config PATH\n"
        "  Connect, log on, subscribe to the configured symbol, print the book.\n\n"
        "  --config PATH    JSON config file, required (see config.example.json)\n"
        "  -h, --help       this help\n\n"
        "Config (all required): root { host, sender, secret{api_key, hmac_secret},\n"
        "                              md{port, target, symbol, depth [, host]} }\n")


def main():
    config_path = ""
    args = sys.argv[1:]
    i = 0
    while i < len(args):
        a = args[i]
        if a == "--config":
            if i + 1 >= len(args):
                sys.stderr.write("--config requires a value\n")
                sys.exit(2)
            i += 1
            config_path = args[i]
        elif a in ("-h", "--help"):
            usage()
            sys.exit(0)
        else:
            sys.stderr.write("unknown option: " + a + "\n")
            usage()
            sys.exit(2)
        i += 1

    if not config_path:
        sys.stderr.write("error: --config PATH is required\n")
        usage()
        sys.exit(2)

    try:
        cfg = fixclient.load_md(config_path)
    except fixclient.ConfigError as e:
        fixclient.error(str(e))
        sys.exit(2)

    # Per spec v1.5 tag 264: 0=full book, 1=top, N>1=best N tiers (max 7).
    if cfg.depth < 0 or cfg.depth > 7:
        fixclient.error('"depth" must be 0 (full book), 1 (top), or 2-7 (best N tiers) in ' + config_path)
        sys.exit(2)

    try:
        client = fixclient.Client(cfg)
    except Exception as e:  # noqa: BLE001 - surface engine/config errors as runtime
        fixclient.error(str(e))
        sys.exit(1)
    client.on_recv = lambda raw: fixclient.handle_market_data(client, raw)

    fixclient.info("connecting to %s:%s as %s -> %s ..." % (cfg.host, cfg.port, cfg.sender, cfg.target))
    client.start()

    # stop() must run on every path out of here, Ctrl-C included, or the engine's
    # threads outlive the interpreter and the process crashes on exit.
    try:
        if not client.wait_logged_on(fixclient.CONNECT_DEADLINE):
            fixclient.error("could not connect/log on to %s:%s within %ss" % (cfg.host, cfg.port, fixclient.CONNECT_DEADLINE))
            sys.exit(1)

        fixclient.info("logged on; subscribing to %s (depth %d)" % (cfg.symbol, cfg.depth))
        client.send_market_data_request(cfg.symbol, cfg.depth, 1)

        while not client.done.wait(0.5):
            pass
    except KeyboardInterrupt:
        pass
    finally:
        if client.logged_on.is_set():
            fixclient.info("shutting down; sending Logout...")
        client.stop()


if __name__ == "__main__":
    main()
