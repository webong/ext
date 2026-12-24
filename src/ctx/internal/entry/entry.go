// Package entry is the ctx executable: a command line. CTX serves no capability contract, so it is
// not an Ext package and ext does not start it; it reaches the engine and the installed adapters
// through Ext's libraries, as any program does.
package entry

import (
	"context"
	"io"
	"os"
	"os/signal"

	"github.com/webong/ext/src/ctx/internal/app"
)

// Main runs ctx for args (without the program name) and returns the process exit code.
func Main(args []string, stdout, stderr io.Writer) int {
	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt)
	defer stop()
	return app.RunContext(ctx, args, stdout, stderr)
}
