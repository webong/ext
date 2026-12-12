package contract

import (
	"bytes"
	"encoding/json"
	"os"
	"reflect"
	"testing"

	"github.com/webong/ext/src/ctx/web/internal/fixtures"
)

func TestWebViewPeerWireFixture(t *testing.T) {
	data, err := os.ReadFile(fixtures.Path(t, "app-view", "v1", "wire.json"))
	if err != nil {
		t.Fatal(err)
	}
	type operation struct {
		Operation string
		Input     json.RawMessage
		Result    json.RawMessage
	}
	var fixture struct {
		Contract struct{ Name, Version string }
		Describe operation
		Request  operation
		Run      operation
	}
	if err := json.Unmarshal(data, &fixture); err != nil {
		t.Fatal(err)
	}
	if fixture.Contract.Name != WebViewPeerName || fixture.Contract.Version != WebViewPeerVersion {
		t.Fatalf("unexpected contract %+v", fixture.Contract)
	}
	for _, item := range []struct {
		name   string
		wire   operation
		input  any
		result any
	}{
		{WebViewDescribe, fixture.Describe, &WebViewDescribeInput{}, &WebViewDescription{}},
		{WebViewRequest, fixture.Request, &WebViewScriptInput{}, &WebViewGrant{}},
		{WebViewRun, fixture.Run, &WebViewRunInput{}, &WebViewRunResult{}},
	} {
		t.Run(item.name, func(t *testing.T) {
			if item.wire.Operation != item.name {
				t.Fatalf("wire operation = %q, want %q", item.wire.Operation, item.name)
			}
			checkWireJSON(t, item.wire.Input, item.input)
			checkWireJSON(t, item.wire.Result, item.result)
		})
	}
}

func checkWireJSON(t *testing.T, wire json.RawMessage, value any) {
	t.Helper()
	decoder := json.NewDecoder(bytes.NewReader(wire))
	decoder.DisallowUnknownFields()
	if err := decoder.Decode(value); err != nil {
		t.Fatal(err)
	}
	encoded, err := json.Marshal(value)
	if err != nil {
		t.Fatal(err)
	}
	var want, got any
	if err := json.Unmarshal(wire, &want); err != nil {
		t.Fatal(err)
	}
	if err := json.Unmarshal(encoded, &got); err != nil {
		t.Fatal(err)
	}
	if !reflect.DeepEqual(got, want) {
		t.Fatalf("wire round trip = %s, want %s", encoded, wire)
	}
}
