#ifndef EXT_SESSION_POSIX_H
#define EXT_SESSION_POSIX_H
#include <sys/types.h>
/* Kills every process of the session leader leads, and every one below it whatever session that is in.
 * A terminal's programs are in many process groups, so killing the leader's ends only some. Returns when
 * none is left, or after a second. What left the session and no longer has a parent in it is not found.
 * The caller has not reaped leader, so the number is still its own. */
void ext_session_kill(pid_t leader);
#endif
