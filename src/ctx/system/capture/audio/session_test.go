package audio

import (
	"encoding/json"
	"os"
	"path/filepath"
	"testing"

	"github.com/webong/ext/src/ctx/system/internal/fixtures"
)

func TestSessionWire(t *testing.T) {
	data, err := os.ReadFile(filepath.Join(fixtures.Dir(t), "audio", "v1", "session.json"))
	if err != nil {
		t.Fatal(err)
	}
	var cases struct {
		Format PCMFormat
		IdleMS int `json:"idle_timeout_ms"`
		Open   []struct {
			OpenRequest
			Name, Code string
		} `json:"open_cases"`
		Transfer []struct {
			ReadResult
			Name, Code string
		} `json:"transfer_cases"`
		Pending ReadResult
	}
	if err := json.Unmarshal(data, &cases); err != nil {
		t.Fatal(err)
	}
	if cases.Format != (PCMFormat{SessionEncoding, SessionSampleRate, SessionChannels}) ||
		cases.IdleMS != SessionIdleMillis || cases.Pending.PCM != nil {
		t.Fatalf("session fixture metadata does not match the contract: %+v", cases)
	}
	for _, c := range cases.Open {
		t.Run(c.Name, func(t *testing.T) {
			c.EndpointID = "approved"
			if got := Code(c.Validate()); got != c.Code {
				t.Fatalf("open code = %q, want %q", got, c.Code)
			}
		})
	}
	for _, c := range cases.Transfer {
		t.Run(c.Name, func(t *testing.T) {
			if got := Code(ValidateSessionPacket(c.PCM, 4)); got != c.Code {
				t.Fatalf("transfer code = %q, want %q", got, c.Code)
			}
		})
	}
}
