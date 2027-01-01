package surface

import (
	"encoding/json"
	"os"
	"path/filepath"
	"testing"

	"github.com/webong/ext/src/ctx/system/internal/fixtures"
)

type sessionCase struct {
	Name      string          `json:"name"`
	Operation string          `json:"operation"`
	Request   json.RawMessage `json:"request"`
	Response  json.RawMessage `json:"response"`
	Code      *string         `json:"code"`
}

func TestSessionFixtures(t *testing.T) {
	data, err := os.ReadFile(filepath.Join(fixtures.Dir(t), "surface", "v1", "session.json"))
	if err != nil {
		t.Fatal(err)
	}
	var cases struct {
		Protocol        string        `json:"protocol"`
		Requests        []sessionCase `json:"requests"`
		Responses       []sessionCase `json:"responses"`
		OperationErrors []sessionCase `json:"operation_errors"`
	}
	if err := json.Unmarshal(data, &cases); err != nil {
		t.Fatal(err)
	}
	if cases.Protocol != SessionProtocol || len(cases.Requests) == 0 || len(cases.Responses) == 0 {
		t.Fatal("missing selected-window wire fixtures")
	}
	codes := fixtures.Codes(t)
	for _, c := range cases.Requests {
		t.Run(c.Operation+"/request/"+c.Name, func(t *testing.T) {
			var err error
			switch c.Operation {
			case "discover":
				err = read[SessionDiscoverRequest](c.Request)
			case "bind", "describe", "activate", "close":
				err = read[SessionWindowRequest](c.Request)
			case "capture":
				err = read[SessionCaptureRequest](c.Request)
			case "input":
				err = read[SessionInputRequest](c.Request)
			case "ax-observe":
				err = read[SessionAXObserveRequest](c.Request)
			case "ax-read":
				err = read[SessionAXReadRequest](c.Request)
			case "ax-set":
				err = read[SessionAXSetRequest](c.Request)
			case "ax-perform":
				err = read[SessionAXPerformRequest](c.Request)
			default:
				t.Fatalf("unknown session operation %q", c.Operation)
			}
			expectCode(t, codes, c.Code, err)
		})
	}
	for _, c := range cases.Responses {
		t.Run(c.Operation+"/response/"+c.Name, func(t *testing.T) {
			var err error
			switch c.Operation {
			case "discover":
				err = readSessionResponse[SessionDiscoverRequest, SessionDiscoverResponse](c)
			case "bind", "describe":
				err = read[SessionWindowDescription](c.Response)
			case "capture":
				err = readSessionResponse[SessionCaptureRequest, SessionCaptureResponse](c)
			case "ax-observe":
				err = readSessionResponse[SessionAXObserveRequest, SessionAXObserveResponse](c)
			case "ax-read":
				err = read[SessionAXReadResponse](c.Response)
			default:
				t.Fatalf("unknown session operation %q", c.Operation)
			}
			expectCode(t, codes, c.Code, err)
		})
	}
	remainingCodes := map[string]bool{
		SessionCodeInvalid: true, SessionCodeDenied: true, SessionCodeUnsupported: true,
		SessionCodeStale: true, SessionCodeNotFocused: true, SessionCodeLimit: true,
		SessionCodeTimeout: true, SessionCodeUnavailable: true, SessionCodeCanceled: true,
	}
	for _, c := range cases.OperationErrors {
		if c.Code == nil || !codes[*c.Code] {
			t.Fatalf("%s has an unknown operation error code", c.Name)
		}
		delete(remainingCodes, *c.Code)
	}
	if len(remainingCodes) != 0 {
		t.Fatalf("session error codes without cases: %v", remainingCodes)
	}
}

func readSessionResponse[Request interface{ ValidateResponse(Response) error }, Response any](c sessionCase) error {
	var request Request
	if err := json.Unmarshal(c.Request, &request); err != nil {
		return invalid("invalid session request: %v", err)
	}
	var response Response
	if err := json.Unmarshal(c.Response, &response); err != nil {
		return invalid("invalid session response: %v", err)
	}
	return request.ValidateResponse(response)
}
