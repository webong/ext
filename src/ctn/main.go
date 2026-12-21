// ctn is a program: a command line on its own, an ext.command/v1 guest when ext starts it.
package main

import (
	"os"

	"github.com/webong/ext/src/ctn/internal/entry"
)

func main() {
	os.Exit(entry.Main(os.Args[1:], os.Stdout, os.Stderr))
}
