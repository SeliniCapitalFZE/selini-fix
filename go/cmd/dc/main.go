// dc - connect to Selini's FIX Drop Copy gateway, log on, and log every received
// message. Read-only: drop copy streams Execution Reports (35=8) and Trade
// Capture Reports (35=AE); there is nothing to subscribe to and nothing to send.
// Go port of cpp/src/dc_main.cpp.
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
		"Usage: dc --config PATH\n"+
			"  Connect to the Drop Copy gateway, log on, and log every received\n"+
			"  message (Execution Report 35=8, Trade Capture Report 35=AE). Read-only.\n\n"+
			"  --config PATH    JSON config file, required (see config.example.json)\n"+
			"  -h, --help       this help\n\n"+
			"Config (all required): root { host, sender, secret{api_key, hmac_secret},\n"+
			"                              dropcopy{port, target [, host]} }\n")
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

	cfg, err := fixclient.LoadDC(configPath)
	if err != nil {
		fixclient.Error(err.Error())
		os.Exit(2)
	}

	c, err := fixclient.NewClient(cfg)
	if err != nil {
		fixclient.Error(err.Error())
		os.Exit(1)
	}
	c.OnRecv = func(raw []byte) { fixclient.HandleDropCopy(raw) }

	sigCh := make(chan os.Signal, 1)
	signal.Notify(sigCh, os.Interrupt, syscall.SIGTERM)

	fixclient.Info(fmt.Sprintf("connecting to %s:%s as %s -> %s (drop copy) ...", cfg.Host, cfg.Port, cfg.Sender, cfg.Target))
	if err := c.Start(); err != nil {
		fixclient.Error(err.Error())
		os.Exit(1)
	}

	if !c.WaitLoggedOn(fixclient.ConnectDeadline) {
		fixclient.Error(fmt.Sprintf("could not connect/log on to %s:%s within %s", cfg.Host, cfg.Port, fixclient.ConnectDeadline))
		c.Stop()
		os.Exit(1)
	}
	fixclient.Info("logged on; listening for drop-copy messages (Ctrl-C to stop)")

	select {
	case <-sigCh:
	case <-c.Done():
	}
	fixclient.Info("shutting down; sending Logout...")
	c.Stop()
}
