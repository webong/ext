// The observation wire records are defined in cengine/ledger/observation; aliases preserve type identity.
package ledger

import shared "github.com/webong/ext/pkg/ext-go/cengine/ledger/observation"

const Namespace = shared.Namespace

type AdapterObservation = shared.AdapterObservation
type InstallerObservation = shared.InstallerObservation
type ContextObservation = shared.ContextObservation
type ResourceObservation = shared.ResourceObservation
type RelationObservation = shared.RelationObservation
type AliasObservation = shared.AliasObservation
type ContextCandidate = shared.ContextCandidate
type ContextProgram = shared.ContextProgram
type Contexts = shared.Contexts
type HostInventory = shared.HostInventory
type OperationRequirements = shared.OperationRequirements
type ShellRequirement = shared.ShellRequirement
type FilesystemRequirement = shared.FilesystemRequirement
type WebviewRequirement = shared.WebviewRequirement
type HostSnapshot = shared.HostSnapshot
type HostCandidates = shared.HostCandidates
type PreparedHost = shared.PreparedHost
type WebviewValidator = shared.WebviewValidator
type HostRequirementError = shared.HostRequirementError

var SafeOrigin = shared.SafeOrigin
