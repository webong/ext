package app

import (
	"errors"
	"fmt"
	"io"
	"path/filepath"
	"strings"

	"github.com/webong/ext/src/ctx/internal/config"
)

// projectFileFlag takes a leading --file <name> or --file=<name> from args. It
// names the project file one command writes; lookup keeps the configured name.
// Only a leading flag is taken, since what follows a selection is the adapter's.
func projectFileFlag(args []string) (string, []string, error) {
	if len(args) == 0 {
		return "", args, nil
	}
	if args[0] == "--file" {
		if len(args) < 2 || args[1] == "" {
			return "", nil, errors.New("--file needs a file name")
		}
		return args[1], args[2:], nil
	}
	if name, ok := strings.CutPrefix(args[0], "--file="); ok {
		if name == "" {
			return "", nil, errors.New("--file needs a file name")
		}
		return name, args[1:], nil
	}
	return "", args, nil
}

// projectFilePath is the project file in the current directory a command writes:
// the one --file named, or the name the resolver looks for (ctx.toml by default).
// When --file names another, it says so, since lookup will not read that file.
func projectFilePath(resolver *config.Resolver, override string, stderr io.Writer) (string, error) {
	name := resolver.ProjectFile
	if override != "" {
		if err := config.ValidProjectFileName(override); err != nil {
			return "", err
		}
		if override != name {
			fmt.Fprintf(stderr, "ctx: note: ctx looks for %s; set file = %q in %s or %s=%s to read %s\n",
				name, override, resolver.ConfigPath, config.ProjectFileEnv, override, override)
		}
		name = override
	}
	return filepath.Join(currentDirectory(), name), nil
}
