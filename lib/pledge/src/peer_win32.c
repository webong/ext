#define WIN32_LEAN_AND_MEAN
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include "peer_io.h"
#include "platform.h"
#include "progress.h"
#include <windows.h>
#include <aclapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef EXT_PEER_SUPPORTED

#define PIPE_PREFIX "\\\\.\\pipe\\ext-peer-"
#define ENDPOINT_SIZE (sizeof(PIPE_PREFIX) + 32)
#define PIPE_BUFFER (64u * 1024u)

struct peer_user {
  TOKEN_USER info;
  BYTE sid[SECURITY_MAX_SID_SIZE];
};

struct ext_peer_listener {
  char path[ENDPOINT_SIZE];
  struct peer_user user;
  ACL *acl;
  SECURITY_DESCRIPTOR descriptor;
  HANDLE pipe;
  OVERLAPPED accept;
  int pending;
};

int ext_peer_endpoint_valid(const char *path) {
  size_t prefix = sizeof(PIPE_PREFIX) - 1;
  return path && strlen(path) == ENDPOINT_SIZE - 1 &&
         !memcmp(path, PIPE_PREFIX, prefix) &&
         strspn(path + prefix, "0123456789abcdef") == 32;
}

static int process_user(HANDLE process, struct peer_user *user) {
  HANDLE token;
  if (!OpenProcessToken(process, TOKEN_QUERY, &token))
    return 0;
  DWORD n;
  BOOL ok = GetTokenInformation(token, TokenUser, user, sizeof *user, &n);
  CloseHandle(token);
  return ok;
}

static ext_pledge_status authenticate_client(HANDLE pipe, PSID expected) {
  ULONG pid;
  if (!GetNamedPipeClientProcessId(pipe, &pid))
    return EXT_PLEDGE_DENIED;
  HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (!process)
    return EXT_PLEDGE_DENIED;
  struct peer_user user;
  int matches = process_user(process, &user) && EqualSid(expected, user.info.User.Sid);
  CloseHandle(process);
  return matches ? EXT_PLEDGE_OK : EXT_PLEDGE_DENIED;
}

static ext_pledge_status authenticate_server(HANDLE pipe) {
  struct peer_user user;
  if (!process_user(GetCurrentProcess(), &user))
    return EXT_PLEDGE_IO;
  PSECURITY_DESCRIPTOR descriptor = NULL;
  PSID owner = NULL;
  DWORD status = GetSecurityInfo(pipe, SE_KERNEL_OBJECT, OWNER_SECURITY_INFORMATION,
                                 &owner, NULL, NULL, NULL, &descriptor);
  /* Use the security descriptor on this already opened pipe instance. Looking
   * up the path again could identify a different server. */
  int matches = status == ERROR_SUCCESS && owner && EqualSid(user.info.User.Sid, owner);
  if (descriptor)
    LocalFree(descriptor);
  return matches ? EXT_PLEDGE_OK : EXT_PLEDGE_DENIED;
}

static HANDLE pipe_instance(ext_peer_listener *listener, DWORD extra) {
  SECURITY_ATTRIBUTES attributes = {
      sizeof attributes, &listener->descriptor, FALSE};
  HANDLE pipe = CreateNamedPipeA(
      listener->path, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | extra,
      PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
      PIPE_UNLIMITED_INSTANCES, PIPE_BUFFER, PIPE_BUFFER, 0, &attributes);
  return pipe == INVALID_HANDLE_VALUE ? NULL : pipe;
}

ext_pledge_status ext_peer_listen_in(const char *dir, ext_peer_listener **out) {
  if (dir) {
    if (out)
      *out = NULL;
    return EXT_PLEDGE_UNSUPPORTED;
  }
  return ext_peer_listen(out);
}

ext_pledge_status ext_peer_listen(ext_peer_listener **out) {
  *out = NULL;
  ext_peer_listener *listener = calloc(1, sizeof *listener);
  if (!listener)
    return EXT_PLEDGE_NOMEM;
  ext_pledge_status result = EXT_PLEDGE_IO;
  uint8_t random[16];
  if (ext_random_bytes(random, sizeof random) ||
      !process_user(GetCurrentProcess(), &listener->user))
    goto fail;
  memcpy(listener->path, PIPE_PREFIX, sizeof(PIPE_PREFIX));
  for (size_t i = 0; i < sizeof random; i++)
    snprintf(listener->path + sizeof(PIPE_PREFIX) - 1 + 2 * i, 3, "%02x",
             random[i]);

  PSID sid = listener->user.info.User.Sid;
  DWORD acl_size = sizeof(ACL) + offsetof(ACCESS_ALLOWED_ACE, SidStart) + GetLengthSid(sid);
  listener->acl = malloc(acl_size);
  if (!listener->acl) {
    result = EXT_PLEDGE_NOMEM;
    goto fail;
  }
  if (!InitializeAcl(listener->acl, acl_size, ACL_REVISION) ||
      !AddAccessAllowedAce(listener->acl, ACL_REVISION, FILE_ALL_ACCESS, sid) ||
      !InitializeSecurityDescriptor(&listener->descriptor, SECURITY_DESCRIPTOR_REVISION) ||
      !SetSecurityDescriptorOwner(&listener->descriptor, sid, FALSE) ||
      !SetSecurityDescriptorDacl(&listener->descriptor, TRUE, listener->acl, FALSE))
    goto fail;
  listener->accept.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
  if (!listener->accept.hEvent)
    goto fail;
  listener->pipe = pipe_instance(listener, FILE_FLAG_FIRST_PIPE_INSTANCE);
  if (!listener->pipe)
    goto fail;
  *out = listener;
  return EXT_PLEDGE_OK;
fail:
  ext_peer_unlisten(listener);
  return result;
}

const char *ext_peer_endpoint(ext_peer_listener *listener) {
  return listener->path;
}

static void cancel_operation(HANDLE pipe, OVERLAPPED *operation) {
  DWORD bytes;
  CancelIoEx(pipe, operation);
  /* A pending operation owns its OVERLAPPED and buffer through completion,
   * including after CancelIoEx races a successful completion. */
  GetOverlappedResult(pipe, operation, &bytes, TRUE);
}

void ext_peer_close(ext_peer_handle pipe) {
  if (pipe)
    CloseHandle(pipe);
}

void ext_peer_unlisten(ext_peer_listener *listener) {
  if (!listener)
    return;
  if (listener->pending)
    cancel_operation(listener->pipe, &listener->accept);
  ext_peer_close(listener->pipe);
  ext_peer_close(listener->accept.hEvent);
  free(listener->acl);
  free(listener);
}

ext_pledge_status ext_peer_accept(ext_peer_listener *listener, ext_peer_handle *out) {
  *out = EXT_PEER_INVALID;
  HANDLE pipe = listener->pipe;
  DWORD error = ERROR_SUCCESS;
  if (listener->pending) {
    DWORD bytes;
    if (!GetOverlappedResult(pipe, &listener->accept, &bytes, FALSE))
      error = GetLastError();
    if (error == ERROR_IO_INCOMPLETE)
      return EXT_PLEDGE_TIMEOUT;
    listener->pending = 0;
  } else {
    HANDLE event = listener->accept.hEvent;
    ResetEvent(event);
    memset(&listener->accept, 0, sizeof listener->accept);
    listener->accept.hEvent = event;
    if (!ConnectNamedPipe(pipe, &listener->accept))
      error = GetLastError();
    if (error == ERROR_IO_PENDING) {
      listener->pending = 1;
      return EXT_PLEDGE_TIMEOUT;
    }
  }
  if (error == ERROR_NO_DATA || error == ERROR_BROKEN_PIPE) {
    DisconnectNamedPipe(pipe);
    return EXT_PLEDGE_TIMEOUT;
  }
  if (error != ERROR_SUCCESS && error != ERROR_PIPE_CONNECTED)
    return EXT_PLEDGE_IO;

  /* Keep a server instance alive across handoff so a different publisher
   * cannot acquire the name between clients. */
  HANDLE replacement = pipe_instance(listener, 0);
  if (!replacement)
    return EXT_PLEDGE_IO;
  listener->pipe = replacement;
  ext_pledge_status result = authenticate_client(pipe, listener->user.info.User.Sid);
  if (result)
    ext_peer_close(pipe);
  else
    *out = pipe;
  return result;
}

ext_pledge_status ext_peer_accept_wait(ext_peer_listener *listener,
                                       intptr_t wake, int timeout_ms) {
  /* With no connection pending, ext_peer_accept starts one. */
  if (!listener->pending)
    return EXT_PLEDGE_OK;
  HANDLE handles[2] = {listener->accept.hEvent, (HANDLE)wake};
  DWORD count = wake == -1 || !wake ? 1 : 2;
  DWORD r = WaitForMultipleObjects(count, handles, FALSE,
                                   timeout_ms < 0 ? INFINITE : (DWORD)timeout_ms);
  if (r == WAIT_FAILED)
    return EXT_PLEDGE_IO;
  return r == WAIT_OBJECT_0 ? EXT_PLEDGE_OK : EXT_PLEDGE_TIMEOUT;
}

static int64_t remaining(int64_t until) {
  return until - ext_mono_ns() / 1000000;
}

ext_pledge_status ext_peer_connect(const char *path, int64_t until,
                                   ext_peer_canceled cancel, void *ctx,
                                   ext_peer_handle *out) {
  *out = EXT_PEER_INVALID;
  if (!ext_peer_endpoint_valid(path))
    return EXT_PLEDGE_INVALID;
  for (;;) {
    if (cancel && cancel(ctx))
      return EXT_PLEDGE_CANCELED;
    int64_t left = remaining(until);
    if (left <= 0)
      return EXT_PLEDGE_TIMEOUT;
    /* Allow the server to identify us without permitting impersonation. */
    HANDLE pipe = CreateFileA(path, FILE_GENERIC_READ | FILE_WRITE_DATA, 0, NULL,
                              OPEN_EXISTING, FILE_FLAG_OVERLAPPED |
                              SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, NULL);
    if (pipe != INVALID_HANDLE_VALUE) {
      ext_pledge_status result = authenticate_server(pipe);
      if (result)
        ext_peer_close(pipe);
      else
        *out = pipe;
      return result;
    }
    DWORD error = GetLastError();
    if (error == ERROR_ACCESS_DENIED)
      return EXT_PLEDGE_DENIED;
    if (error == ERROR_FILE_NOT_FOUND)
      return EXT_PLEDGE_NOT_FOUND;
    if (error != ERROR_PIPE_BUSY)
      return EXT_PLEDGE_IO;
    if (!WaitNamedPipeA(path, (DWORD)(left > 25 ? 25 : left))) {
      error = GetLastError();
      if (error == ERROR_FILE_NOT_FOUND)
        return EXT_PLEDGE_NOT_FOUND;
      if (error != ERROR_SEM_TIMEOUT)
        return EXT_PLEDGE_IO;
    }
  }
}

static ext_pledge_status transfer_chunk(HANDLE pipe, OVERLAPPED *operation,
                                        char *data, DWORD size, int write,
                                        int64_t until, ext_peer_canceled cancel,
                                        void *ctx, DWORD *bytes) {
  if (cancel && cancel(ctx))
    return EXT_PLEDGE_CANCELED;
  if (remaining(until) <= 0)
    return EXT_PLEDGE_TIMEOUT;
  HANDLE event = operation->hEvent;
  ResetEvent(event);
  memset(operation, 0, sizeof *operation);
  operation->hEvent = event;
  BOOL done = write ? WriteFile(pipe, data, size, NULL, operation)
                    : ReadFile(pipe, data, size, NULL, operation);
  if (done)
    return GetOverlappedResult(pipe, operation, bytes, FALSE) && *bytes
               ? EXT_PLEDGE_OK
               : EXT_PLEDGE_IO;
  if (GetLastError() != ERROR_IO_PENDING)
    return EXT_PLEDGE_IO;
  ext_pledge_status result;
  for (;;) {
    if (cancel && cancel(ctx)) {
      result = EXT_PLEDGE_CANCELED;
      break;
    }
    int64_t left = remaining(until);
    if (left <= 0) {
      result = EXT_PLEDGE_TIMEOUT;
      break;
    }
    DWORD wait = WaitForSingleObject(event, (DWORD)(left > 25 ? 25 : left));
    if (wait == WAIT_OBJECT_0)
      return GetOverlappedResult(pipe, operation, bytes, FALSE) && *bytes
                 ? EXT_PLEDGE_OK
                 : EXT_PLEDGE_IO;
    if (wait != WAIT_TIMEOUT) {
      result = EXT_PLEDGE_IO;
      break;
    }
  }
  cancel_operation(pipe, operation);
  return result;
}

ext_pledge_status ext_peer_transfer(ext_peer_handle pipe, char *data, size_t len,
                                     int write, int64_t until,
                                     ext_peer_canceled cancel, void *ctx) {
  if (!len)
    return EXT_PLEDGE_OK;
  OVERLAPPED operation = {0};
  operation.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
  if (!operation.hEvent)
    return EXT_PLEDGE_IO;
  ext_pledge_status result = EXT_PLEDGE_OK;
  while (len && !result) {
    DWORD bytes = 0;
    DWORD size = len > PIPE_BUFFER ? PIPE_BUFFER : (DWORD)len;
    result = transfer_chunk(pipe, &operation, data, size, write, until, cancel,
                            ctx, &bytes);
    if (!result) {
      data += bytes;
      len -= bytes;
    }
  }
  CloseHandle(operation.hEvent);
  return result;
}

void ext_peer_finish(ext_peer_handle pipe, int64_t until, ext_peer_canceled cancel,
                     void *ctx) {
  /* Stop when the client closes after reading Content-Length, or at the
   * exchange deadline. FlushFileBuffers could wait for a client indefinitely. */
  char byte;
  ext_peer_transfer(pipe, &byte, 1, 0, until, cancel, ctx);
}
#endif
