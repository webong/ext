package inference

import (
	"errors"
	"testing"

	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/guest/stream"
	"github.com/webong/ext/src/ctn/contract/inference"
	"github.com/webong/ext/src/ctn/internal/contracttest"
)

func TestContractFixtures(t *testing.T) {
	var operations []string
	for _, operation := range Operations() {
		operations = append(operations, operation.Name)
	}
	contracttest.Check(t, contracttest.Dir(t, "intelligence", "inference", "v1"),
		Protocol, operations,
		map[string]contracttest.Type{
			"Empty":                 contracttest.Of[struct{}](),
			"Limits":                contracttest.Of[inference.Limits](),
			"ProviderInfo":          contracttest.Of[inference.ProviderInfo](),
			"Health":                contracttest.Of[health](),
			"ModelInfo":             contracttest.Of[inference.ModelInfo](),
			"ModelList":             contracttest.Of[[]inference.ModelInfo](),
			"TokenUsage":            contracttest.Of[inference.TokenUsage](),
			"MediaReference":        contracttest.Of[inference.MediaReference](),
			"Part":                  contracttest.Of[inference.Part](),
			"ToolDefinition":        contracttest.Of[inference.ToolDefinition](),
			"ToolCall":              contracttest.Of[inference.ToolCall](),
			"Message":               contracttest.Of[inference.Message](),
			"GenerationRequest":     contracttest.Of[inference.GenerationRequest](),
			"GenerationResponse":    contracttest.Of[inference.GenerationResponse](),
			"GenerationEvent":       contracttest.Of[inference.GenerationEvent](),
			"EmbeddingRequest":      contracttest.Of[inference.EmbeddingRequest](),
			"Embedding":             contracttest.Of[inference.Embedding](),
			"EmbeddingResponse":     contracttest.Of[inference.EmbeddingResponse](),
			"TranscriptionRequest":  contracttest.Of[inference.TranscriptionRequest](),
			"TranscriptionSegment":  contracttest.Of[inference.TranscriptionSegment](),
			"TranscriptionWord":     contracttest.Of[inference.TranscriptionWord](),
			"TranscriptionResponse": contracttest.Of[inference.TranscriptionResponse](),
			"SpeechRequest":         contracttest.Of[inference.SpeechRequest](),
			"StreamHandle":          contracttest.Of[stream.OpenResponse](),
			"StreamOpen":            contracttest.Of[streamOpenParams](),
		})
}

// Every declared code is a category of its own, and it survives the wire.
func TestContractErrors(t *testing.T) {
	for _, code := range contracttest.Errors(t, contracttest.Dir(t, "intelligence", "inference", "v1")) {
		category := inference.Category(code)
		if code != "invalidResponse" && category == inference.ErrInvalidResponse {
			t.Errorf("ctn has no category for %q", code)
		}
		var sent *plugin.RemoteError
		if err := pluginError(category); !errors.As(err, &sent) || sent.Code != code {
			t.Errorf("%q is sent as %v", code, err)
		} else if !errors.Is(inferenceError(sent), category) {
			t.Errorf("%q is not received as its category", code)
		}
	}
}
