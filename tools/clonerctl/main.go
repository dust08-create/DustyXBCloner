// Copyright (C) 2026 DustyXBCloner contributors
// SPDX-License-Identifier: GPL-2.0-only
package main

import (
	"encoding/json"
	"flag"
	"fmt"
	"os"
)

func usage() {
	fmt.Fprintf(os.Stderr, `clonerctl - Remote debug & warm-relaunch CLI for DustyXBCloner dev builds

Usage:
  clonerctl [-host <ip-or-hostname>] [-port 7722] status
  clonerctl [-host <ip-or-hostname>] [-port 7722] logs
  clonerctl [-host <ip-or-hostname>] [-port 7722] run <local.xbe>

Environment:
  CLONER_HOST   Default Xbox IP or hostname (default: dustyxbcloner.local)
`)
}

func main() {
	defaultHost := os.Getenv("CLONER_HOST")
	if defaultHost == "" {
		defaultHost = "dustyxbcloner.local"
	}

	host := flag.String("host", defaultHost, "Target Xbox IP or mDNS hostname")
	port := flag.Int("port", DefaultPort, "Target UDP control port")
	flag.Usage = usage
	flag.Parse()

	args := flag.Args()
	if len(args) < 1 {
		usage()
		os.Exit(2)
	}

	client := NewClient(*host, *port)

	switch args[0] {
	case "status":
		st, _, err := client.Status()
		if err != nil {
			fmt.Fprintf(os.Stderr, "error: %v\n", err)
			os.Exit(1)
		}
		pretty, _ := json.MarshalIndent(st, "", "  ")
		fmt.Println(string(pretty))

	case "logs":
		logs, err := client.Logs()
		if err != nil {
			fmt.Fprintf(os.Stderr, "error: %v\n", err)
			os.Exit(1)
		}
		fmt.Print(logs)

	case "run":
		if len(args) < 2 {
			fmt.Fprintln(os.Stderr, "error: run requires <local.xbe>")
			os.Exit(2)
		}
		if err := client.RunXBE(args[1]); err != nil {
			fmt.Fprintf(os.Stderr, "error: %v\n", err)
			os.Exit(1)
		}
		fmt.Printf("Uploaded %s and triggered warm relaunch on %s\n", args[1], client.Addr)

	default:
		fmt.Fprintf(os.Stderr, "unknown command %q\n", args[0])
		usage()
		os.Exit(2)
	}
}
