/* What tests/confine_windows.c runs inside an AppContainer: one operation, answered "ok" or "refused" on
 * standard output; in a terminal, tests/terminal_windows.c; or, as "guest", a JSON-line guest whose one operation reads a file. It links nothing
 * but the system, which is all a container can load. */
#define WIN32_LEAN_AND_MEAN
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <aclapi.h>
#include <fcntl.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int can_open(const char *path, DWORD access, DWORD how) {
  HANDLE h = CreateFileA(path, access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, how, 0, NULL);
  if (h == INVALID_HANDLE_VALUE) return 0;
  CloseHandle(h);
  return 1;
}
static SOCKET connect_to(const char *address, int port) {
  struct sockaddr_in a = {0};
  a.sin_family = AF_INET;
  a.sin_port = htons((u_short)port);
  inet_pton(AF_INET, address, &a.sin_addr);
  SOCKET s = socket(AF_INET, SOCK_STREAM, 0);
  u_long nonblocking = 1, blocking = 0;
  if (s == INVALID_SOCKET || ioctlsocket(s, FIONBIO, &nonblocking)) return INVALID_SOCKET;
  if (connect(s, (struct sockaddr *)&a, sizeof a)) { /* a refused container waits and is never told */
    struct pollfd p = {s, POLLOUT, 0};
    int error = 0, n = sizeof error;
    if (WSAGetLastError() != WSAEWOULDBLOCK || WSAPoll(&p, 1, 3000) != 1 || getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&error, &n) || error) return INVALID_SOCKET;
  }
  ioctlsocket(s, FIONBIO, &blocking);
  return s;
}
static int proxy_port(void) {
  const char *at = getenv("HTTPS_PROXY");
  int port = 0;
  return at && sscanf(at, "http://127.0.0.1:%d", &port) == 1 ? port : 0;
}
static void through_proxy(const char *target) {
  char text[4096];
  int n = 0, got, tunnel = strncmp(target, "http://", 7) != 0;
  SOCKET s = connect_to("127.0.0.1", proxy_port());
  if (s == INVALID_SOCKET) {
    printf("no connection");
    return;
  }
  int length = snprintf(text, sizeof text, tunnel ? "CONNECT %s HTTP/1.1\r\n\r\n" : "GET %s HTTP/1.1\r\n\r\n", target);
  send(s, text, length, 0);
  if (tunnel) {
    while (n < (int)sizeof text - 1 && recv(s, text + n, 1, 0) == 1) {
      text[++n] = 0;
      if (strstr(text, "\r\n\r\n")) break;
    }
    text[n] = 0;
    printf("%.3s", n > 12 ? text + 9 : "?");
    if (n < 12 || strncmp(text + 9, "200", 3)) return;
    send(s, "ping", 4, 0);
    shutdown(s, SD_SEND);
    printf(" ");
    n = 0;
  }
  while (n < (int)sizeof text - 1 && (got = recv(s, text + n, (int)sizeof text - 1 - n, 0)) > 0) n += got;
  text[n] = 0;
  char *body = strstr(text, "\r\n\r\n");
  if (tunnel) printf("%s", text);
  else printf("%.3s %s", n > 12 ? text + 9 : "?", body ? body + 4 : "");
}
/* Gives everybody everything to a file, as its owner may. */
static int can_open_up(char *path) {
  return !SetNamedSecurityInfoA(path, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, NULL, NULL);
}
static int can_start(const char *program) {
  STARTUPINFOA startup = {0};
  PROCESS_INFORMATION process;
  char command[1024];
  DWORD code = 1;
  startup.cb = sizeof startup;
  snprintf(command, sizeof command, "\"%s\" exit 0", program);
  if (!CreateProcessA(program, command, NULL, NULL, FALSE, 0, NULL, NULL, &startup, &process)) return 0;
  WaitForSingleObject(process.hProcess, 10000);
  GetExitCodeProcess(process.hProcess, &code);
  return code == 0;
}
static int guest(const char *descriptor) {
  static char line[65536];
  while (fgets(line, sizeof line, stdin)) {
    const char *id = strstr(line, "\"id\":\""), *path = strstr(line, "\"path\":\"");
    char name[256] = "", file[1024] = "";
    if (!strstr(line, "session.hello")) {
      if (id) sscanf(id + 6, "%255[^\"]", name);
      if (path) sscanf(path + 8, "%1023[^\"]", file);
      printf("{\"apiVersion\":\"ext.io.pc/v1\",\"id\":\"%s\",\"payload\":{\"read\":%s}}\n", name, can_open(file, GENERIC_READ, OPEN_EXISTING) ? "true" : "false");
    } else
      printf("{\"apiVersion\":\"ext.io.pc/v1\",\"id\":\"hello\",\"payload\":%s}\n", descriptor);
    fflush(stdout);
  }
  return 0;
}

/* Writes a line to the console at once. The C runtime writes a console a character at a time, and a
 * frame drawn in the middle of a line leaves the line in two places. */
static void say(const char *text) {
  DWORD n;
  WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), text, (DWORD)strlen(text), &n, NULL);
}
/* In a terminal: its size, a line typed into it, its next size, and then a code. */
static int terminal(void) {
  HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
  CONSOLE_SCREEN_BUFFER_INFO now, next;
  char line[256], text[300];
  if (!GetConsoleScreenBufferInfo(out, &now)) return 1;
  snprintf(text, sizeof text, "size %dx%d.\r\n", now.srWindow.Right - now.srWindow.Left + 1, now.srWindow.Bottom - now.srWindow.Top + 1);
  say(text);
  if (!fgets(line, sizeof line, stdin)) return 2;
  line[strcspn(line, "\r\n")] = 0;
  snprintf(text, sizeof text, "got [%s].\r\n", line);
  say(text);
  for (int i = 0; i < 1000; i++) {
    if (GetConsoleScreenBufferInfo(out, &next) && next.srWindow.Right != now.srWindow.Right) {
      snprintf(text, sizeof text, "now %dx%d.\r\n", next.srWindow.Right - next.srWindow.Left + 1, next.srWindow.Bottom - next.srWindow.Top + 1);
      say(text);
      return 7;
    }
    Sleep(10);
  }
  return 4;
}
/* Starts one more of itself, says both, and waits. */
static int tree(const char *self, int more) {
  STARTUPINFOA startup = {0};
  PROCESS_INFORMATION process = {0};
  char command[1024];
  startup.cb = sizeof startup;
  snprintf(command, sizeof command, "\"%s\" alone", self);
  if (more && !CreateProcessA(self, command, NULL, NULL, FALSE, 0, NULL, NULL, &startup, &process)) return 1;
  if (more) {
    char text[64];
    snprintf(text, sizeof text, "pids %lu %lu.\r\n", GetCurrentProcessId(), process.dwProcessId);
    say(text);
  }
  fflush(stdout);
  Sleep(INFINITE);
  return 0;
}

int main(int argc, char **argv) {
  const char *op = argc > 1 ? argv[1] : "", *arg = argc > 2 ? argv[2] : "";
  WSADATA data;
  int ok = 0;
  WSAStartup(MAKEWORD(2, 2), &data);
  _setmode(_fileno(stdout), _O_BINARY);
  if (!strcmp(op, "guest")) return guest(arg);
  if (!strcmp(op, "exit")) return atoi(arg);
  if (!strcmp(op, "terminal")) return terminal();
  if (!strcmp(op, "wait")) return say("waits.\r\n"), Sleep(INFINITE), 0;
  if (!strcmp(op, "tree") || !strcmp(op, "alone")) return tree(argv[0], op[0] == 't');
  if (!strcmp(op, "proxy")) return through_proxy(arg), 0;
  if (!strcmp(op, "environment")) return printf("%s", getenv(arg) ? getenv(arg) : "unset"), 0;
  if (!strcmp(op, "directory")) {
    char here[MAX_PATH];
    GetCurrentDirectoryA(MAX_PATH, here);
    return printf("%s", here), 0;
  }
  if (!strcmp(op, "read")) ok = can_open(arg, GENERIC_READ, OPEN_EXISTING);
  else if (!strcmp(op, "write")) ok = can_open(arg, GENERIC_WRITE, CREATE_ALWAYS);
  else if (!strcmp(op, "write-temp")) {
    char path[1024];
    snprintf(path, sizeof path, "%s\\f", getenv("TEMP"));
    ok = can_open(path, GENERIC_WRITE, CREATE_ALWAYS);
  } else if (!strcmp(op, "replace")) ok = can_open(arg, GENERIC_WRITE, CREATE_ALWAYS) && DeleteFileA(arg) && CreateDirectoryA(arg, NULL) && RemoveDirectoryA(arg);
  else if (!strcmp(op, "remove")) ok = DeleteFileA(arg);
  else if (!strcmp(op, "open-up")) ok = can_open_up((char *)arg);
  else if (!strcmp(op, "connect")) ok = connect_to("127.0.0.1", atoi(arg)) != INVALID_SOCKET;
  else if (!strcmp(op, "remote")) ok = connect_to(arg, 443) != INVALID_SOCKET;
  else if (!strcmp(op, "start")) ok = can_start(arg);
  else if (!strcmp(op, "parent")) ok = OpenProcess(PROCESS_VM_READ | PROCESS_QUERY_INFORMATION, FALSE, (DWORD)atoi(arg)) != NULL;
  else if (!strcmp(op, "clipboard")) ok = OpenClipboard(NULL) && GetClipboardData(CF_UNICODETEXT);
  else if (!strcmp(op, "allocate")) ok = VirtualAlloc(NULL, (SIZE_T)atoi(arg) << 20, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) != NULL;
  else return 3;
  printf("%s", ok ? "ok" : "refused");
  return 0;
}
