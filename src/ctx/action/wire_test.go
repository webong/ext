package action

import (
	contract "github.com/webong/ext/src/ctx/system/service/action"
	inv "github.com/webong/ext/src/ctx/system/service/inventory"
)

// The ext.io/v1 responses a test adapter returns.

func preparedFrom(p contract.Plan) contract.Prepared {
	expected := p.Expected
	return contract.Prepared{APIVersion: contract.EnvelopeVersion, Kind: "response", Verb: contract.VerbPrepare, Outcome: "ok",
		Precondition: p.Precondition, Expected: &expected, Privilege: p.Privilege, Data: &contract.Summary{Summary: p.Summary}}
}
func executed(outcome string, exitCode *int64) contract.Execution {
	e := contract.Execution{APIVersion: contract.EnvelopeVersion, Kind: "response", Verb: contract.VerbExecute, Outcome: outcome}
	if exitCode != nil {
		e.Data = &contract.ExecutionData{ExitCode: exitCode}
	}
	return e
}
func verified(outcome string, report inv.Report) contract.Verification {
	return contract.Verification{APIVersion: contract.EnvelopeVersion, Kind: "response", Verb: contract.VerbVerify, Outcome: outcome, Evidence: &contract.Evidence{Inventory: report}}
}
