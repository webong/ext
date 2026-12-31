package realtime

import (
	"testing"

	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	"github.com/webong/ext/src/ctn/contract/inference"
	domain "github.com/webong/ext/src/ctn/contract/realtime"
	"github.com/webong/ext/src/ctn/internal/contracttest"
)

func TestContractFixtures(t *testing.T) {
	var operations []string
	for _, operation := range Descriptor(plugin.Identity{}).Contracts[0].Operations {
		operations = append(operations, operation.Name)
	}
	contracttest.Check(t, contracttest.Dir(t, "intelligence", "realtime", "v1"),
		Protocol, operations,
		map[string]contracttest.Type{
			"Empty":       contracttest.Of[struct{}](),
			"OpenRequest": contracttest.Of[domain.OpenRequest](),
			"Session":     contracttest.With(validateID),
			"Text":        contracttest.With(textMethod().ValidateInput),
			"Audio":       contracttest.With(audioMethod().ValidateInput),
			"ToolResult":  contracttest.With(toolMethod().ValidateInput),
			"Truncation":  contracttest.With(truncationMethod().ValidateInput),
			"TokenUsage":  contracttest.Of[inference.TokenUsage](),
			"ToolCall":    contracttest.Of[inference.ToolCall](),
			"Event":       contracttest.Of[domain.Event](),
		})
}
