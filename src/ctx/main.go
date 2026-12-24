// ctx is a program: a command line. It is not an Ext package; it uses Ext through its libraries.
package main

import (
	"os"

	"github.com/webong/ext/src/ctx/internal/entry"
)

func main() {
	os.Exit(entry.Main(os.Args[1:], os.Stdout, os.Stderr))
}
