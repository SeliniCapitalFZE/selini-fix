// md - connect to Selini's FIX gateway, subscribe to a symbol, and print the
// book. Read-only. Go port of cpp/src/md_main.cpp; config (incl. credentials)
// from JSON, see config.example.json.
package main

import (
	"fmt"
	"os"
	"os/signal"
	"syscall"

	"selinicapital.ae/fixsample/internal/fixclient"
)

func usage() {
	fmt.Fprint(os.Stderr,
		"Usage: md --config PATH\n"+
			"  Connect, log on, subscribe to the configured symbol, print the book.\n\n"+
			"  --config PATH    JSON config file, required (see config.example.json)\n"+
			"  -h, --help       this help\n\n"+
			"Config (all required): root { host, sender, secret{api_key, hmac_secret},\n"+
			"                              md{port, target, symbol, depth [, host]} }\n")
}

func main() {
	configPath := ""
	args := os.Args[1:]
	for i := 0; i < len(args); i++ {
		switch args[i] {
		case "--config":
			if i+1 >= len(args) {
				fmt.Fprintln(os.Stderr, "--config requires a value")
				os.Exit(2)
			}
			i++
			configPath = args[i]
		case "-h", "--help":
			usage()
			os.Exit(0)
		default:
			fmt.Fprintf(os.Stderr, "unknown option: %s\n", args[i])
			usage()
			os.Exit(2)
		}
	}
	if configPath == "" {
		fmt.Fprintln(os.Stderr, "error: --config PATH is required")
		usage()
		os.Exit(2)
	}

	cfg, err := fixclient.LoadMD(configPath)
	if err != nil {
		fixclient.Error(err.Error())
		os.Exit(2)
	}
	// Per spec v1.5 tag 264: 0=full book, 1=top, N>1=best N tiers (max 7).
	if cfg.Depth < 0 || cfg.Depth > 7 {
		fixclient.Error("\"depth\" must be 0 (full book), 1 (top), or 2-7 (best N tiers) in " + configPath)
		os.Exit(2)
	}

	c, err := fixclient.NewClient(cfg)
	if err != nil {
		fixclient.Error(err.Error())
		os.Exit(1)
	}
	c.OnRecv = func(raw []byte) { fixclient.HandleMarketData(c, raw) }

	sigCh := make(chan os.Signal, 1)
	signal.Notify(sigCh, os.Interrupt, syscall.SIGTERM)

	fixclient.Info(fmt.Sprintf("connecting to %s:%s as %s -> %s ...", cfg.Host, cfg.Port, cfg.Sender, cfg.Target))
	if err := c.Start(); err != nil {
		fixclient.Error(err.Error())
		os.Exit(1)
	}

	if !c.WaitLoggedOn(fixclient.ConnectDeadline) {
		fixclient.Error(fmt.Sprintf("could not connect/log on to %s:%s within %s", cfg.Host, cfg.Port, fixclient.ConnectDeadline))
		c.Stop()
		os.Exit(1)
	}
	fixclient.Info(fmt.Sprintf("logged on; subscribing to %s (depth %d)", cfg.Symbol, cfg.Depth))
	if err := c.SendMarketDataRequest(cfg.Symbol, cfg.Depth, 1); err != nil {
		fixclient.Error(err.Error())
		c.Stop()
		os.Exit(1)
	}

	select {
	case <-sigCh:
	case <-c.Done():
	}
	fixclient.Info("shutting down; sending Logout...")
	c.Stop()
}
