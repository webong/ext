package desktop

import (
	"bytes"
	"encoding/json"
	"os"
	"path/filepath"
	"reflect"
	"testing"

	"github.com/webong/ext/src/ctx/system/capture/media"
	"github.com/webong/ext/src/ctx/system/internal/fixtures"
)

type fixtureCase struct {
	Name      string          `json:"name"`
	Operation string          `json:"operation"`
	Request   json.RawMessage `json:"request"`
	Response  json.RawMessage `json:"response"`
	Code      *string         `json:"code"`
}

type fixtureFile struct {
	Version         int            `json:"version"`
	About           string         `json:"about"`
	Protocol        string         `json:"protocol"`
	Limits          map[string]int `json:"limits"`
	Boundaries      []string       `json:"boundaries"`
	Operations      []string       `json:"operations"`
	Events          []string       `json:"events"`
	States          []string       `json:"states"`
	Requests        []fixtureCase  `json:"requests"`
	Responses       []fixtureCase  `json:"responses"`
	OperationErrors []fixtureCase  `json:"operation_errors"`
}

func loadFixtures(t *testing.T) fixtureFile {
	t.Helper()
	var file fixtureFile
	data, err := os.ReadFile(filepath.Join(fixtures.Dir(t), "surface", "v1", "desktop.json"))
	if err != nil {
		t.Fatal(err)
	}
	if err := json.Unmarshal(data, &file); err != nil {
		t.Fatal(err)
	}
	if file.Version != 1 || file.Protocol != Protocol {
		t.Fatalf("fixtures are %d %q, want 1 %q", file.Version, file.Protocol, Protocol)
	}
	return file
}

func TestFixtureVocabulary(t *testing.T) {
	file := loadFixtures(t)
	limits := map[string]int{
		"maxPoints": MaxPoints, "maxScale": MaxScale, "maxDisplays": MaxDisplays,
		"maxCreateTimeoutMs": MaxCreateTimeoutMS, "maxTimeoutMs": MaxTimeoutMS,
		"maxArgs": MaxArgs, "maxArgBytes": MaxArgBytes, "maxEnvNames": MaxEnvNames, "maxEnvNameBytes": MaxEnvNameBytes,
		"maxWindows": MaxWindows, "maxEvents": MaxEvents, "maxRegions": MaxRegions,
		"maxCursorBytes": MaxCursorBytes, "maxProcessStartIdBytes": MaxProcessStartIDBytes,
	}
	if !reflect.DeepEqual(file.Limits, limits) {
		t.Errorf("limits %v, want %v", file.Limits, limits)
	}
	if !reflect.DeepEqual(file.Boundaries, Boundaries) {
		t.Errorf("boundaries %v, want %v", file.Boundaries, Boundaries)
	}
	operations := []string{OperationCreate, OperationAttach, OperationDescribe, OperationLaunch, OperationWindows, OperationWait, OperationDetach, OperationDestroy}
	if !reflect.DeepEqual(file.Operations, operations) {
		t.Errorf("operations %v, want %v", file.Operations, operations)
	}
	if !reflect.DeepEqual(file.Events, EventKinds) {
		t.Errorf("events %v, want %v", file.Events, EventKinds)
	}
	if want := []string{StateRunning, StateEnded}; !reflect.DeepEqual(file.States, want) {
		t.Errorf("states %v, want %v", file.States, want)
	}
}

func TestFixtureRequests(t *testing.T) {
	file := loadFixtures(t)
	codes := fixtures.Codes(t)
	if len(file.Requests) == 0 {
		t.Fatal("no request cases")
	}
	for _, c := range file.Requests {
		t.Run(c.Operation+"/"+c.Name, func(t *testing.T) {
			var err error
			switch c.Operation {
			case OperationCreate:
				err = read[CreateRequest](c.Request)
			case OperationAttach:
				err = read[AttachRequest](c.Request)
			case OperationDescribe, OperationDetach, OperationDestroy:
				err = read[Request](c.Request)
			case OperationLaunch:
				err = read[LaunchRequest](c.Request)
			case OperationWindows:
				err = read[WindowsRequest](c.Request)
			case OperationWait:
				err = read[WaitRequest](c.Request)
			default:
				t.Fatalf("unknown operation %q", c.Operation)
			}
			expectCode(t, codes, c.Code, err)
		})
	}
}

func TestFixtureResponses(t *testing.T) {
	file := loadFixtures(t)
	codes := fixtures.Codes(t)
	if len(file.Responses) == 0 {
		t.Fatal("no response cases")
	}
	for _, c := range file.Responses {
		t.Run(c.Operation+"/"+c.Name, func(t *testing.T) {
			var err error
			switch c.Operation {
			case OperationCreate:
				err = readResponse[CreateRequest, CreateResponse](c)
			case OperationAttach:
				err = read[AttachResponse](c.Response)
			case OperationDetach:
				err = strict(c.Response, &DetachResponse{})
			case OperationDescribe:
				err = read[DescribeResponse](c.Response)
			case OperationLaunch:
				err = read[LaunchResponse](c.Response)
			case OperationWindows:
				err = readResponse[WindowsRequest, WindowsResponse](c)
			case OperationWait:
				err = readResponse[WaitRequest, WaitResponse](c)
			case OperationDestroy:
				err = strict(c.Response, &DestroyResponse{})
			default:
				t.Fatalf("unknown operation %q", c.Operation)
			}
			expectCode(t, codes, c.Code, err)
		})
	}
}

// Every code an operation can fail with has a case, and every case names a known operation and
// a code the contract allows.
func TestFixtureOperationErrors(t *testing.T) {
	file := loadFixtures(t)
	codes := fixtures.Codes(t)
	remaining := map[string]bool{
		CodeInvalid: true, CodeStale: true, CodeLimit: true, CodeDenied: true,
		CodeUnsupported: true, CodeTimeout: true, CodeUnavailable: true, CodeCanceled: true,
	}
	allowed := map[string]bool{}
	for code := range remaining {
		allowed[code] = true
	}
	for _, c := range file.OperationErrors {
		if c.Code == nil || !codes[*c.Code] || !allowed[*c.Code] {
			t.Fatalf("%s has a code the contract does not allow", c.Name)
		}
		if !contains(file.Operations, c.Operation) {
			t.Fatalf("%s names an unknown operation %q", c.Name, c.Operation)
		}
		delete(remaining, *c.Code)
	}
	if len(remaining) != 0 {
		t.Fatalf("codes without cases: %v", remaining)
	}
}

func read[T interface{ Validate() error }](raw json.RawMessage) error {
	var value T
	if err := strict(raw, &value); err != nil {
		return err
	}
	return value.Validate()
}

func readResponse[Request interface{ ValidateResponse(Response) error }, Response any](c fixtureCase) error {
	var request Request
	if err := strict(c.Request, &request); err != nil {
		return err
	}
	var response Response
	if err := strict(c.Response, &response); err != nil {
		return err
	}
	return request.ValidateResponse(response)
}

// strict decodes and refuses a field the contract does not define.
func strict(raw json.RawMessage, into any) error {
	decoder := json.NewDecoder(bytes.NewReader(raw))
	decoder.DisallowUnknownFields()
	if err := decoder.Decode(into); err != nil {
		return invalid("%v", err)
	}
	return nil
}

func expectCode(t *testing.T, codes map[string]bool, want *string, err error) {
	t.Helper()
	if want == nil {
		if err != nil {
			t.Fatalf("rejected: %v", err)
		}
		return
	}
	if !codes[*want] {
		t.Fatalf("code %q is not in tests/fixtures/system/codes.json", *want)
	}
	if err == nil {
		t.Fatalf("accepted, want %s", *want)
	}
	if got := Code(err); got != *want {
		t.Fatalf("code %q, want %q (err %v)", got, *want, err)
	}
}

// A desktop is a capture endpoint of ext.system.media/v1 whose id is its handle and whose only
// kind and format are video and jpeg (tests/fixtures/system/media/v1, section desktop).
func TestFixtureMediaEndpoint(t *testing.T) {
	data, err := os.ReadFile(filepath.Join(fixtures.Dir(t), "media", "v1", "session.json"))
	if err != nil {
		t.Fatal(err)
	}
	var file struct {
		Desktop struct {
			About     string                 `json:"about"`
			Endpoints media.SessionEndpoints `json:"endpoints"`
			Open      media.SessionOpen      `json:"open"`
			Read      media.SessionRead      `json:"read"`
		} `json:"desktop"`
	}
	if err := strict(data, &struct {
		Endpoints json.RawMessage `json:"endpoints"`
		Open      json.RawMessage `json:"open"`
		Pending   json.RawMessage `json:"pending"`
		Read      json.RawMessage `json:"read"`
		Desktop   json.RawMessage `json:"desktop"`
	}{}); err != nil {
		t.Fatal(err)
	}
	if err := json.Unmarshal(data, &file); err != nil {
		t.Fatal(err)
	}
	section := file.Desktop
	if len(section.Endpoints.Endpoints) != 1 {
		t.Fatalf("desktop endpoints = %+v", section.Endpoints)
	}
	endpoint := section.Endpoints.Endpoints[0]
	if err := Handle(endpoint.ID).Validate(); err != nil {
		t.Fatalf("endpoint id %q is not a desktop handle: %v", endpoint.ID, err)
	}
	if !reflect.DeepEqual(endpoint.Kinds, []media.SampleKind{media.SessionVideo}) ||
		!reflect.DeepEqual(endpoint.Formats, []media.SampleFormat{media.SessionJPEG}) {
		t.Fatalf("a desktop endpoint has kind video and format jpeg only: %+v", endpoint)
	}
	if section.Endpoints.MaxSampleBytes != media.SessionMaxSampleBytes {
		t.Fatalf("maxSampleBytes = %d", section.Endpoints.MaxSampleBytes)
	}
	if section.Open.Endpoint != endpoint.ID || !reflect.DeepEqual(section.Open.Kinds, endpoint.Kinds) {
		t.Fatalf("open = %+v", section.Open)
	}
	sample := section.Read.Sample
	if sample == nil || sample.Kind != media.SessionVideo || sample.Format != media.SessionJPEG {
		t.Fatalf("sample = %+v", sample)
	}
	if err := sample.Validate(); err != nil {
		t.Fatal(err)
	}
}
