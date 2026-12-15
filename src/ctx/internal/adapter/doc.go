// Package adapter is ctx's view of the adapters installed for this user: the ctx.adapter/v1
// metadata and the runtimes ctx gives meaning to (browser, computer, manager), over the engine.
// The package store, digests, trust records and the adapter contract's arguments and environment
// are lib/pledge's, reached through pkg/ext-go/cgoengine/pledge; installing, packing and trusting
// packages for people is `ext package`.
package adapter
