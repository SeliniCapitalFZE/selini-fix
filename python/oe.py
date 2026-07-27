#!/usr/bin/env python3
"""oe - build a market FIX New Order Single (35=D) from command-line flags and
print the marshalled wire message. Without --send that is all it does; with
--send it connects, logs on, transmits the order, and prints Execution Reports.
Python port of the Go/C++ oe client."""

import os
import sys
import time

import fixclient


def usage():
    sys.stderr.write(
        "Usage: oe.py --config PATH --symbol SYM --side buy|sell --qty QTY\n"
        "             [--clordid ID] [--send]\n"
        "  Build a market New Order Single (35=D) and print the marshalled FIX message.\n"
        "  Without --send this is all it does; with --send it connects, logs on,\n"
        "  and TRANSMITS the order (a REAL order against the configured endpoint).\n\n"
        "  --config PATH    JSON config; uses root host/sender/secret + oe{port,target[,host]}\n"
        "  --symbol SYM     symbol, formatted BASE/QUOTE\n"
        "  --side           buy | sell\n"
        "  --qty QTY        order quantity\n"
        "  --clordid ID     ClOrdID (tag 11); auto-generated if omitted\n"
        "  --send           transmit the order live (otherwise marshal-only)\n"
        "  -h, --help       this help\n")


def _positive(s):
    try:
        return float(s) > 0
    except ValueError:
        return False


def _run_live_order(cfg, order):
    try:
        client = fixclient.Client(cfg)
    except Exception as e:  # noqa: BLE001
        fixclient.error(str(e))
        return 1
    client.on_recv = lambda raw: fixclient.handle_execution(client, raw)

    fixclient.info("connecting to %s:%s as %s -> %s ..." % (cfg.host, cfg.port, cfg.sender, cfg.target))
    client.start()

    # stop() must run on every path out of here; see the note in md.py.
    try:
        if not client.wait_logged_on(fixclient.CONNECT_DEADLINE):
            fixclient.error("could not connect/log on to %s:%s within %ss" % (cfg.host, cfg.port, fixclient.CONNECT_DEADLINE))
            return 1

        fixclient.info("logged on; sending order " + order.cl_ord_id)
        client.send_order(order)
        client.done.wait(10)  # terminal status or 10s timeout
    except KeyboardInterrupt:
        pass
    finally:
        if client.logged_on.is_set():
            fixclient.info("shutting down; sending Logout...")
        client.stop()
    return 0


def main():
    config_path = symbol = side_arg = qty = clordid = ""
    send = False

    args = sys.argv[1:]
    i = 0

    def val(name):
        nonlocal i
        i += 1
        if i >= len(args):
            sys.stderr.write(name + " requires a value\n")
            sys.exit(2)
        return args[i]

    while i < len(args):
        a = args[i]
        if a == "--config":
            config_path = val("--config")
        elif a == "--symbol":
            symbol = val("--symbol")
        elif a == "--side":
            side_arg = val("--side")
        elif a == "--qty":
            qty = val("--qty")
        elif a == "--clordid":
            clordid = val("--clordid")
        elif a == "--send":
            send = True
        elif a in ("-h", "--help"):
            usage()
            sys.exit(0)
        else:
            sys.stderr.write("unknown option: " + a + "\n")
            usage()
            sys.exit(2)
        i += 1

    if not config_path:
        fixclient.error("--config PATH is required")
        usage()
        sys.exit(2)
    if not symbol:
        fixclient.error("--symbol is required")
        sys.exit(2)

    if side_arg == "buy":
        side = "1"
    elif side_arg == "sell":
        side = "2"
    else:
        fixclient.error("--side must be buy or sell")
        sys.exit(2)

    if not qty or not _positive(qty):
        fixclient.error("--qty must be a number > 0")
        sys.exit(2)

    try:
        cfg = fixclient.load_oe(config_path)
    except fixclient.ConfigError as e:
        fixclient.error(str(e))
        sys.exit(2)

    if not clordid:
        clordid = "OE-%d-%d" % (int(time.time()), os.getpid())
    order = fixclient.Order(cl_ord_id=clordid, symbol=symbol, side=side, qty=qty)

    # Marshal and display the wire message (always).
    fixclient.info("marshalled New Order Single (market %s %s %s):" % (side_arg, qty, symbol))
    print(fixclient.marshal_order(order, cfg.sender, cfg.target), flush=True)

    if send:
        sys.exit(_run_live_order(cfg, order))

    fixclient.info("dry run: order not sent (pass --send to transmit)")


if __name__ == "__main__":
    main()
