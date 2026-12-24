// cto is a program: a command line on its own, and the guest of its installed package when a host starts it on the command socket.
package main

import (
	"os"

	"github.com/webong/ext/src/cto/internal/entry"
)

func main() {
	os.Exit(entry.Main(os.Args[1:], os.Stdout, os.Stderr))
}
