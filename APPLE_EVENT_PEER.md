# ExtAppleEventPeer

Publish owner-configured typed macOS commands with Ext's existing peer host.
The sending application owns its Automation consent and target selection.

```swift
import ExtAppleEventPeer
import ExtPluginGuest
import ExtPluginPeer
import ExtSystem

let target = try SystemAppleEvent.target(bundleIdentifier: configuredBundleID)
let commands = AppleEventCommandHost { invocation in
    try await owner.authorize(invocation) // throw on denial
}
try await commands.register(AppleEventCommand(
    id: "read-status", eventClass: configuredClass, eventID: configuredEvent,
    replyType: .string, maxReplyBytes: 1024), target: target)
let service = try await commands.makeService(
    identity: Identity(id: "app/commands", revision: configuredRevision),
    authorize: owner.authorizeTransportCall)
let publication = try PeerHost(ledgerPath: sharedLedgerPath).publish(service)
// Keep publication alive; close/unregister commands when the owner detaches.
```

The versioned wire and native acceptance command are documented in
`src/ctx/system/service/appleevent/README.md`. No remote request can supply
native event mappings or select another application.
