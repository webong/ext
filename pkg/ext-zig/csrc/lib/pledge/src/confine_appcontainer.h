#ifndef EXT_CONFINE_APPCONTAINER_H
#define EXT_CONFINE_APPCONTAINER_H
/* What channel_win32.c asks of the Windows driver. CreateProcess confines the child as it makes it, so
 * there is no step in the child: the channel gives CreateProcess the container and the job its limits. */
#include "confine.h"
#if defined(EXT_CONFINE_APPCONTAINER)
#include "ext_socket.h"
/* The SECURITY_CAPABILITIES of the child. */
void *ext_appcontainer_capabilities(ext_confinement *, size_t *size);
int ext_appcontainer_children(const ext_confinement *); /* whether it may start processes */
/* Limits and UI restrictions, on the job the child joins before it runs. */
int ext_appcontainer_limit(const ext_confinement *, void *job);
/* The user's folder that holds those of containers, as LOCALAPPDATA names it; the caller frees it. */
char *ext_appcontainer_local_folder(void);
/* The egress proxy's listening socket, which the caller then owns; or BAD_SOCKET. */
ext_socket ext_appcontainer_listener(ext_confinement *);
#endif
#endif
