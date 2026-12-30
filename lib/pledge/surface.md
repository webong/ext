# Desktops of one's own

[`ext_pledge_surface.h`](include/ext_pledge_surface.h) is for programs that provide desktops: it holds the
rules of `ext.system.surface.desktop/v1` and of the two contracts served beside it, and what every
provider of such desktops does alike. It draws nothing and starts nothing; the platform packages do that.

It is in the host library (`EXT::host`) and not in the guest core, so no other guest carries it.

## The rules

`ext_pledge_surface_check_request` checks a request of `ext.system.surface.desktop/v1`,
`ext.system.surface.session/v1`, or `ext.system.media/v1` as a desktop serves it (video, from an
endpoint whose id is the desktop's handle). `ext_pledge_surface_check_response` checks an answer of the desktop
contract against its request. Both are held to [the shared fixtures](../../tests/fixtures/system/surface/v1/README.md).

- A request with a field that the contract does not define, or with the same field twice, is invalid.
- An answer may carry more than the contract defines, so that an older caller can read a newer guest.
- `EXT_PLEDGE_SURFACE_FROM_VM_HOST` lets a launch carry `values`, which a VM's host sends to the guest in it.

## The desktops of a provider

A provider whose desktops each run in a machine of their own, with a guest inside that serves the
contracts, supplies five callbacks: `open`, `call`, `running`, `stop` and `release`.
`ext_pledge_surface_desktops_call` then serves every operation of the three contracts:

- It checks the caller's request and the guest's answer. A guest's bad answer is `unavailable`.
- It keeps the limit, counting desktops that are being created or that would not stop.
- It remembers which desktop named a window or a media session, and sends later calls there. A guest
  can't take a handle that another desktop named. Each desktop is remembered for its last 4096 handles.
- It asks every desktop for `discover` and `endpoints` and joins the lists.
- It gives a guest half a second less than the caller has.
- A desktop that has ended can be described and destroyed, and nothing else.
- `destroy` succeeds once the machine has stopped. Until then the handle and its place stay.

Calls may run at once, and no callback runs with a lock held. A callback that must not overlap another
is for the backend to serialize.

## Who uses it

[`system.desktop.linux`](../../pkg/ext-linux/act/desktop/guest/README.md) checks its requests with it.
[`ExtDesktop`](../../pkg/ext-darwin/act/desktop/README.md) on macOS and
[`Ext.Desktop.Windows`](../../pkg/ext-windows/act/desktop/README.md) manage their desktops with it. Its tests,
`ext_surface_rules_test` and `ext_surface_desktops_test`, run with the engine's.
