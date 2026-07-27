#!/usr/bin/env python3
"""dc - connect to Selini's FIX Drop Copy gateway, log on, and log every received
message. Read-only: drop copy streams Execution Reports (35=8) and Trade Capture
Reports (35=AE); there is nothing to subscribe to and nothing to send. Python port
of the Go/C++ dc client."""

import sys

import fixclient


def usage():
    sys.stderr.write(
        "Usage: dc.py --config PATH\n"
        "  Connect to the Drop Copy gateway, log on, and log every received\n"
        "  message (Execution Report 35=8, Trade Capture Report 35=AE). Read-only.\n\n"
        "  --config PATH    JSON config file, required (see config.example.json)\n"
        "  -h, --help       this help\n\n"
        "Config (all required): root { host, sender, secret{api_key, hmac_secret},\n"
        "                              dropcopy{port, target [, host]} }\n")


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
        cfg = fixclient.load_dc(config_path)
    except fixclient.ConfigError as e:
        fixclient.error(str(e))
        sys.exit(2)

    try:
        client = fixclient.Client(cfg)
    except Exception as e:  # noqa: BLE001
        fixclient.error(str(e))
        sys.exit(1)
    client.on_recv = lambda raw: fixclient.handle_drop_copy(raw)

    fixclient.info("connecting to %s:%s as %s -> %s (drop copy) ..." % (cfg.host, cfg.port, cfg.sender, cfg.target))
    client.start()

    # stop() must run on every path out of here; see the note in md.py.
    try:
        if not client.wait_logged_on(fixclient.CONNECT_DEADLINE):
            fixclient.error("could not connect/log on to %s:%s within %ss" % (cfg.host, cfg.port, fixclient.CONNECT_DEADLINE))
            sys.exit(1)

        fixclient.info("logged on; listening for drop-copy messages (Ctrl-C to stop)")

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
