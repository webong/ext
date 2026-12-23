#!/usr/bin/env bash
# runtime/python/sdk: the Python SDK (pkg/ext-python) and its guest under the Go process host.
. "$(dirname "$0")/../../lib.sh"
scripts/lang/python.sh test
(cd pkg/ext-go/engine && go test -count=1 -run '^TestPythonGuest$' ./plugin/plugintest)
