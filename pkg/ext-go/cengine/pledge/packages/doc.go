// Package packages validates, resolves, verifies and authors ext.io/v1 manifests
// (packagekit) on the plugin engine, lib/pledge, through its library interface in
// every build: linked with cgo and the ext_cengine tag, or opened through purego.
// It is separate from the root cgoengine package so a program that only needs
// sessions and guests does not pull in packagekit and its dependencies.
package packages
