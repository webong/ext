package app

import (
	"encoding/json"
	"errors"
	"fmt"
	"reflect"
	"testing"

	"github.com/webong/ext/pkg/ext-go/cgoengine/pledge"
	"github.com/webong/ext/src/ctn/internal/contentverify"
	"github.com/webong/ext/src/ctn/internal/contracttest"
	"github.com/webong/ext/src/ctn/internal/sandboxadmission"
)

// What ctn reads and writes of the two contracts it has a generated binding of is what their
// envelope cases say.

func TestAdmissionEnvelopeCases(t *testing.T) {
	open := func(operation, kind string, raw json.RawMessage) error {
		if kind == "request" {
			var request sandboxadmission.RequestEnvelope[sandboxadmission.Request]
			if err := pledge.Decode(raw, &request); err != nil {
				return err
			}
			data, err := request.Open(operation)
			if err != nil {
				return err
			}
			return sameJSON(raw, sandboxadmission.NewRequest(operation, request.Claim, data))
		}
		var response sandboxadmission.ResponseEnvelope[sandboxadmission.Result]
		if err := pledge.Decode(raw, &response); err != nil {
			return err
		}
		data, err := response.Open(operation)
		if err != nil {
			return err
		}
		return sameJSON(raw, sandboxadmission.NewResponse(operation, data))
	}
	contracttest.Envelopes(t, contracttest.Dir(t, "sandbox", "admission", "v1"), open)
}

func TestVerifyEnvelopeCases(t *testing.T) {
	open := func(operation, kind string, raw json.RawMessage) error {
		if kind == "request" {
			var request contentverify.RequestEnvelope[contentverify.Request]
			if err := pledge.Decode(raw, &request); err != nil {
				return err
			}
			data, err := request.Open(operation)
			if err != nil {
				return err
			}
			return sameJSON(raw, contentverify.NewRequest(operation, request.Claim, data))
		}
		var response contentverify.ResponseEnvelope[contentverify.Result]
		if err := pledge.Decode(raw, &response); err != nil {
			return err
		}
		data, err := response.Open(operation)
		if err != nil {
			return err
		}
		return sameJSON(raw, contentverify.NewResponse(operation, data))
	}
	contracttest.Envelopes(t, contracttest.Dir(t, "content", "verify", "v1"), open)
}

// sameJSON reports a value that does not encode as want.
func sameJSON(want json.RawMessage, value any) error {
	encoded, err := json.Marshal(value)
	if err != nil {
		return err
	}
	var a, b any
	if err := errors.Join(json.Unmarshal(want, &a), json.Unmarshal(encoded, &b)); err != nil {
		return err
	}
	if !reflect.DeepEqual(a, b) {
		return fmt.Errorf("it is encoded as %s", encoded)
	}
	return nil
}
