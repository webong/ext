package app

import (
	"context"
	"encoding/json"
	"flag"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"runtime"

	"github.com/webong/ext/pkg/ext-go/cengine/agenda"
	"github.com/webong/ext/pkg/ext-go/cengine/library"
	workflow "github.com/webong/ext/src/ctx/action"
	"github.com/webong/ext/src/ctx/internal/graphapi"
	contract "github.com/webong/ext/src/ctx/system/service/action"
)

func actionAgenda() (*agenda.Library, error) {
	if path := os.Getenv("EXT_AGENDA_LIBRARY"); path != "" {
		return agenda.Open(path)
	}
	if _, ok := library.Provided("ext_agenda"); ok {
		lib, err := library.OpenProvided("ext_agenda", "")
		if err != nil {
			return nil, err
		}
		return agenda.Bind(lib)
	}
	exe, err := os.Executable()
	if err != nil {
		return nil, err
	}
	name := "libext_agenda.so"
	if runtime.GOOS == "darwin" {
		name = "libext_agenda.dylib"
	}
	if runtime.GOOS == "windows" {
		name = "ext_agenda.dll"
	}
	return agenda.Open(filepath.Join(filepath.Dir(exe), "ext-lib", name))
}

func actionCommand(args []string, stdout, stderr io.Writer) int {
	if len(args) == 0 {
		fmt.Fprintln(stderr, "ctx action: plan --installer NAME --request FILE | approve RUN DIGEST | execute RUN | resume RUN | status RUN")
		return 2
	}
	ctx := context.Background()
	graph, err := graphapi.Open(configHomePath())
	if err != nil {
		return reportError(stderr, err)
	}
	defer graph.Close()
	lib, err := actionAgenda()
	if err != nil {
		return reportError(stderr, err)
	}
	host := workflow.Host{Agenda: lib, Store: graph.Store, Open: openActionSession}
	var output any
	switch args[0] {
	case "plan":
		flags := flag.NewFlagSet("action plan", flag.ContinueOnError)
		flags.SetOutput(stderr)
		installer := flags.String("installer", "", "installed adapter name")
		request := flags.String("request", "", "intent JSON file")
		if flags.Parse(args[1:]) != nil || flags.NArg() != 0 || *installer == "" || *request == "" {
			return 2
		}
		var file *os.File
		file, err = os.Open(*request)
		if err != nil {
			break
		}
		var data []byte
		data, err = io.ReadAll(io.LimitReader(file, contract.MaxBytes+1))
		file.Close()
		if err != nil {
			break
		}
		var input contract.Prepare
		err = contract.Decode(data, &input)
		if err == nil {
			output, err = host.Plan(ctx, *installer, input)
		}
	case "approve":
		if len(args) != 3 {
			return 2
		}
		err = host.Approve(ctx, args[1], args[2])
		if err == nil {
			output, err = host.Status(ctx, args[1])
		}
	case "execute", "resume":
		if len(args) != 2 {
			return 2
		}
		err = host.Execute(ctx, args[1], args[0] == "resume")
		if err == nil {
			output, err = host.Status(ctx, args[1])
		}
	case "status":
		if len(args) != 2 {
			return 2
		}
		output, err = host.Status(ctx, args[1])
	default:
		return 2
	}
	if err != nil {
		return reportError(stderr, err)
	}
	if err = json.NewEncoder(stdout).Encode(output); err != nil {
		return reportError(stderr, err)
	}
	return 0
}

func openActionSession(ctx context.Context, name string) (workflow.Session, error) {
	return workflow.OpenInstalled(ctx, adapterStore(), name, currentDirectory())
}
