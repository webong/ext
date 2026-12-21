package media

import (
	"encoding/json"
	"errors"
	"os"
	"path/filepath"
	"testing"

	"github.com/webong/ext/src/ctx/system/internal/fixtures"
)

func TestSessionWire(t *testing.T) {
	path := filepath.Join(fixtures.Dir(t), "media", "v1", "session.json")
	data, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	var fixture struct {
		Endpoints SessionEndpoints
		Open      SessionOpen
		Read      SessionRead
		Pending   SessionRead
	}
	if err := json.Unmarshal(data, &fixture); err != nil {
		t.Fatal(err)
	}
	if len(fixture.Endpoints.Endpoints) != 1 || fixture.Endpoints.Endpoints[0].ID != fixture.Open.Endpoint ||
		fixture.Endpoints.MaxSampleBytes != SessionMaxSampleBytes ||
		fixture.Endpoints.MaxDurationMS != SessionMaxDurationMS ||
		fixture.Endpoints.IdleTimeoutMS != SessionIdleTimeoutMS {
		t.Fatalf("invalid capture discovery fixture: %+v", fixture.Endpoints)
	}
	if fixture.Pending.Sample != nil || fixture.Read.Sample == nil {
		t.Fatalf("invalid pending or sample fixture: %+v", fixture)
	}
	sample := *fixture.Read.Sample
	if err := sample.Validate(); err != nil {
		t.Fatal(err)
	}
	if sample.Kind != fixture.Open.Kinds[0] || len(sample.Bytes) != 4 {
		t.Fatalf("unexpected selected kind or PCM bytes: %+v", sample)
	}
	sample.Bytes = sample.Bytes[:2]
	if err := sample.Validate(); !errors.Is(err, ErrInvalidSessionSample) {
		t.Fatalf("partial PCM error = %v", err)
	}
	sample.Bytes = make([]byte, SessionMaxSampleBytes+4)
	if err := sample.Validate(); !errors.Is(err, ErrSessionSampleLimit) {
		t.Fatalf("oversize sample error = %v", err)
	}
}
