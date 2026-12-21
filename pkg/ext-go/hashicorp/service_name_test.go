package hashicorp

import (
	"os"
	"regexp"
	"testing"
)

// TestServiceNameMatchesTheProto keeps the gRPC service the Go code serves and calls the one
// runtime.proto defines for other SDKs: ext.io.v1.Runtime with Handshake and Invoke.
func TestServiceNameMatchesTheProto(t *testing.T) {
	const want = "ext.io.v1.Runtime"
	if runtimeService.ServiceName != want {
		t.Fatalf("service = %q, want %q", runtimeService.ServiceName, want)
	}
	proto, err := os.ReadFile("runtime.proto")
	if err != nil {
		t.Fatal(err)
	}
	pkg := regexp.MustCompile(`(?m)^package ([\w.]+);`).FindSubmatch(proto)
	service := regexp.MustCompile(`(?m)^service (\w+) \{`).FindSubmatch(proto)
	if pkg == nil || service == nil || string(pkg[1])+"."+string(service[1]) != want {
		t.Fatalf("runtime.proto defines %q.%q, want %s", pkg, service, want)
	}
	methods := map[string]bool{}
	for _, m := range runtimeService.Methods {
		methods[m.MethodName] = true
		if !regexp.MustCompile(`rpc ` + m.MethodName + `\(`).Match(proto) {
			t.Errorf("runtime.proto has no rpc %s", m.MethodName)
		}
	}
	if !methods["Handshake"] || !methods["Invoke"] {
		t.Errorf("methods = %v, want Handshake and Invoke", methods)
	}
}
