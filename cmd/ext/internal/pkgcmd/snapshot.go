package pkgcmd

import (
	"github.com/webong/ext/cmd/ext/internal/registry"
	"github.com/webong/ext/pkg/ext-go/cengine/plugin/host"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/host/store"
	"io"
)

func snapshotCommand(installed store.Installed, declared Declared, options host.Options, s *store.Store, trust *Trust) registry.Command {
	command := Command(installed, declared, options)
	command.Run = func(args []string, stdout, stderr io.Writer) int {
		return runCommandGraph(installed, declared, options, s, trust, args, stdout, stderr)
	}
	return command
}
