// oe - build a FIX New Order Single (35=D) from command-line flags and print the
// marshalled wire message. Without --send that is all it does; with --send it
// connects, logs on, transmits the order, and prints Execution Reports. Go port
// of cpp/src/oe_main.cpp.
package main

import (
	"fmt"
	"os"
	"os/signal"
	"strconv"
	"syscall"
	"time"

	"selinicapital.ae/fixsample/internal/fixclient"
)

func usage() {
	fmt.Fprint(os.Stderr,
		"Usage: oe --config PATH --symbol SYM --side buy|sell --qty QTY\n"+
			"          [--clordid ID] [--send]\n"+
			"  Build a market New Order Single (35=D) and print the marshalled FIX message.\n"+
			"  Without --send this is all it does; with --send it connects, logs on,\n"+
			"  and TRANSMITS the order (a REAL order against the configured endpoint).\n\n"+
			"  --config PATH    JSON config; uses root host/sender/secret + oe{port,target[,host]}\n"+
			"  --symbol SYM     symbol, formatted BASE/QUOTE\n"+
			"  --side           buy | sell\n"+
			"  --qty QTY        order quantity\n"+
			"  --clordid ID     ClOrdID (tag 11); auto-generated if omitted\n"+
			"  --send           transmit the order live (otherwise marshal-only)\n"+
			"  -h, --help       this help\n")
}

func positive(s string) bool {
	f, err := strconv.ParseFloat(s, 64)
	return err == nil && f > 0
}

func genClOrdID() string {
	return fmt.Sprintf("OE-%d-%d", time.Now().Unix(), os.Getpid())
}

func main() {
	var configPath, symbol, sideArg, qty, clordid string
	var send bool

	args := os.Args[1:]
	i := 0
	val := func(name string) string {
		i++
		if i >= len(args) {
			fmt.Fprintf(os.Stderr, "%s requires a value\n", name)
			os.Exit(2)
		}
		return args[i]
	}
	for ; i < len(args); i++ {
		switch a := args[i]; a {
		case "--config":
			configPath = val("--config")
		case "--symbol":
			symbol = val("--symbol")
		case "--side":
			sideArg = val("--side")
		case "--qty":
			qty = val("--qty")
		case "--clordid":
			clordid = val("--clordid")
		case "--send":
			send = true
		case "-h", "--help":
			usage()
			os.Exit(0)
		default:
			fmt.Fprintf(os.Stderr, "unknown option: %s\n", a)
			usage()
			os.Exit(2)
		}
	}

	if configPath == "" {
		fixclient.Error("--config PATH is required")
		usage()
		os.Exit(2)
	}
	if symbol == "" {
		fixclient.Error("--symbol is required")
		os.Exit(2)
	}

	var side string
	switch sideArg {
	case "buy":
		side = "1"
	case "sell":
		side = "2"
	default:
		fixclient.Error("--side must be buy or sell")
		os.Exit(2)
	}

	if qty == "" || !positive(qty) {
		fixclient.Error("--qty must be a number > 0")
		os.Exit(2)
	}

	cfg, err := fixclient.LoadOE(configPath)
	if err != nil {
		fixclient.Error(err.Error())
		os.Exit(2)
	}

	if clordid == "" {
		clordid = genClOrdID()
	}
	order := fixclient.Order{ClOrdID: clordid, Symbol: symbol, Side: side, Qty: qty}

	// Marshal and display the wire message (always).
	fixclient.Info(fmt.Sprintf("marshalled New Order Single (market %s %s %s):", sideArg, qty, symbol))
	fmt.Println(fixclient.MarshalOrder(order, cfg.Sender, cfg.Target))

	if send {
		os.Exit(runLiveOrder(cfg, order))
	}
	fixclient.Info("dry run: order not sent (pass --send to transmit)")
}

// runLiveOrder connects, logs on, sends the order, prints Execution Reports until
// a terminal status or a 10s timeout, then logs out. Mirrors oe_main.cpp.
func runLiveOrder(cfg fixclient.Config, order fixclient.Order) int {
	c, err := fixclient.NewClient(cfg)
	if err != nil {
		fixclient.Error(err.Error())
		return 1
	}
	c.OnRecv = func(raw []byte) { fixclient.HandleExecution(c, raw) }

	sigCh := make(chan os.Signal, 1)
	signal.Notify(sigCh, os.Interrupt, syscall.SIGTERM)

	fixclient.Info(fmt.Sprintf("connecting to %s:%s as %s -> %s ...", cfg.Host, cfg.Port, cfg.Sender, cfg.Target))
	if err := c.Start(); err != nil {
		fixclient.Error(err.Error())
		return 1
	}
	if !c.WaitLoggedOn(fixclient.ConnectDeadline) {
		fixclient.Error(fmt.Sprintf("could not connect/log on to %s:%s within %s", cfg.Host, cfg.Port, fixclient.ConnectDeadline))
		c.Stop()
		return 1
	}
	fixclient.Info("logged on; sending order " + order.ClOrdID)
	if err := c.SendOrder(order); err != nil {
		fixclient.Error(err.Error())
		c.Stop()
		return 1
	}

	select {
	case <-sigCh:
	case <-c.Done():
	case <-time.After(10 * time.Second):
	}
	fixclient.Info("shutting down; sending Logout...")
	c.Stop()
	return 0
}
