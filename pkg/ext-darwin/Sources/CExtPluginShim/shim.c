/* SwiftPM requires a C target to contain a source file. Swift cannot import
 * macros defined by an expression, so ExtPluginExports restates this constant;
 * the assertion fails the build if ext_pledge_guest.h ever changes it. */
#include "ext_pledge_guest.h"
#include "ext_pledge_shim.h"

_Static_assert(EXT_PLEDGE_GUEST_MAX_FRAME_BYTES == 25165824u,
               "update extPluginMaxFrameBytes in ExtPluginExports to match ext_pledge_guest.h");
