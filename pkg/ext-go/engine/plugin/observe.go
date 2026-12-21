package plugin

import (
	"context"
	"time"
)

// Event contains bounded metadata, never request/response payloads or error
// messages. Observers can derive logs, counters, latency histograms and spans.
type Event struct {
	Stage     string
	Identity  Identity
	Contract  ContractRef
	Operation string
	RequestID string
	Duration  time.Duration
	Code      string
}

// Observer is synchronous and must be fast, concurrency-safe and nonblocking.
// ctx permits integration with the host's own tracing system. Observers must
// not panic. No global logger, exporter, payload capture or telemetry is used.
type Observer func(context.Context, Event)
