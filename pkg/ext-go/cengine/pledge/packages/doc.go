// Package packages validates, resolves, verifies and authors ext.io/v1 manifests
// (packagekit) on the plugin engine, lib/pledge, through its library interface
// (cengine/pledge.Default, over whichever driver the program holds). It is separate
// from cengine/pledge so a program that only needs sessions does not pull in packagekit.
package packages
