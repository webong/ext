package contract

import "encoding/json"

const (
	WebViewPeerName    = "web.view"
	WebViewPeerVersion = "v1"
	WebViewDescribe    = "view.describe"
	WebViewRequest     = "script.request"
	WebViewRun         = "script.run"

	WorldIsolated = "isolated"
)

// WebViewProfile describes one exact timing, frame and content world combination.
type WebViewProfile struct {
	Timing string `json:"timing"`
	Frames string `json:"frames"`
	World  string `json:"world"`
}

type WebViewDescribeInput struct {
	Target string `json:"target"`
}

// WebViewDescription describes the selected registration and current document.
// FutureProfiles describes local app registration hooks, which the peer cannot call.
type WebViewDescription struct {
	Handle         string           `json:"handle"`
	ScriptIDs      []string         `json:"scriptIds"`
	Profiles       []WebViewProfile `json:"profiles"`
	FutureProfiles []WebViewProfile `json:"futureProfiles"`
}

type WebViewScriptInput struct {
	Handle   string `json:"handle"`
	ScriptID string `json:"scriptId"`
}

// WebViewGrant is a short-lived, single-use bearer secret bound to the
// reviewed script ID and selected view and document.
type WebViewGrant struct {
	Grant string `json:"grant"`
}

type WebViewRunInput struct {
	WebViewScriptInput
	Grant string `json:"grant"`
}

type WebViewRunResult struct {
	Result json.RawMessage `json:"result"`
}
