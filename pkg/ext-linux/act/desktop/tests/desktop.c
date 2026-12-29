/* Runs the compositor against real programs: each check is on what a program received or drew. */
#define _GNU_SOURCE
#include "ext_desktop.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define CHECK(condition)                                                    \
  do {                                                                      \
    if (!(condition)) {                                                     \
      fprintf(stderr, "%s:%d: failed: %s\n", __FILE__, __LINE__, #condition); \
      exit(1);                                                              \
    }                                                                       \
  } while (0)

static const char *program, *x11_program;
static char dir[] = "/tmp/ext-desktop-test-XXXXXX";
static ext_desktop *d;

static double seconds(void) {
  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  return (double)now.tv_sec + (double)now.tv_nsec / 1e9;
}
/* Serves the desktop until the condition holds. */
#define UNTIL(condition)                       \
  do {                                         \
    double limit = seconds() + 5;              \
    while (!(condition) && seconds() < limit) ext_desktop_dispatch(d, 10); \
    CHECK(condition);                          \
  } while (0)

static char *path(const char *name) {
  static char paths[8][128];
  static int next;
  char *p = paths[next++ % 8];
  snprintf(p, sizeof paths[0], "%s/%s", dir, name);
  return p;
}
static char *slurp(const char *name) {
  static char text[1 << 20] = "\n"; /* so that every line has a newline before it */
  FILE *f = fopen(path(name), "r");
  size_t n = f ? fread(text + 1, 1, sizeof text - 2, f) : 0;
  if (f) fclose(f);
  text[n + 1] = 0;
  return text + 1;
}
static bool logged(const char *name, const char *line) {
  char want[256];
  snprintf(want, sizeof want, "\n%s\n", line);
  return strstr(slurp(name) - 1, want);
}
/* What a program typed, in order. */
static bool typed(const char *name, const char *want) {
  static char got[1 << 20];
  char *save = NULL;
  size_t n = 0;
  for (char *line = strtok_r(slurp(name), "\n", &save); line; line = strtok_r(NULL, "\n", &save))
    if (!strncmp(line, "text ", 5)) n += (size_t)sprintf(got + n, "%s", line + 5);
    else if (!strcmp(line, "key Return")) got[n++] = '\n';
  got[n] = 0;
  return !strcmp(got, want);
}
static void clear(const char *name) { CHECK(!truncate(path(name), 0)); }

static char *const env[] = {"PATH=/usr/bin:/bin", "KEEP=yes", "DISPLAY=:0", "WAYLAND_DISPLAY=wayland-9",
                            "DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/1000/bus", NULL};

static pid_t start(const char *name, const char *color, const char *w, const char *h, const char *a, const char *b) {
  pid_t pid;
  char *argv[] = {(char *)program, path(name), (char *)color, (char *)w, (char *)h, (char *)a, (char *)b, NULL};
  CHECK(ext_desktop_launch(d, argv, env, &pid) == EXT_DESKTOP_OK);
  return pid;
}
static ext_desktop_window open_window(const char *name, const char *color, const char *w, const char *h, const char *a, const char *b) {
  ext_desktop_window windows[8];
  size_t before = ext_desktop_windows(d, windows, 8);
  pid_t pid = start(name, color, w, h, a, b);
  UNTIL(ext_desktop_windows(d, windows, 8) == before + 1);
  CHECK(windows[0].pid == pid && windows[0].focused && windows[0].process_start_id[0]);
  return windows[0];
}
static uint32_t pixel(const ext_desktop_image *image, int x, int y) {
  const uint8_t *p = image->pixels + 4 * (y * image->width + x);
  return (uint32_t)p[3] << 24 | (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2];
}
static uint32_t captured(uint64_t id, int x, int y) {
  ext_desktop_image image;
  CHECK(ext_desktop_capture_window(d, id, 1 << 24, &image) == EXT_DESKTOP_OK);
  uint32_t value = pixel(&image, x, y);
  free(image.pixels);
  return value;
}
static uint32_t shown(int x, int y) {
  ext_desktop_image image;
  if (ext_desktop_capture(d, 1 << 24, &image)) return 0;
  uint32_t value = pixel(&image, x, y);
  free(image.pixels);
  return value;
}
static bool alive(pid_t pid) { return !kill(pid, 0); }

static void create(int width, int height, double scale, bool socket) {
  ext_desktop_options options = {width, height, scale, socket ? dir : NULL, false};
  CHECK(ext_desktop_create(&options, &d) == EXT_DESKTOP_OK);
}

static void test_options(void) {
  ext_desktop_options bad[] = {{0, 100, 1, NULL, false}, {100, 8193, 1, NULL, false}, {100, 100, 0.5, NULL, false}, {100, 100, 5, NULL, false}};
  for (int i = 0; i < 4; i++) CHECK(ext_desktop_create(&bad[i], &d) == EXT_DESKTOP_INVALID);
  ext_desktop_options open = {100, 100, 1, "/tmp", false}; /* others can enter it */
  CHECK(ext_desktop_create(&open, &d) == EXT_DESKTOP_UNAVAILABLE);
  create(100, 100, 1, true);
  ext_desktop *second;
  ext_desktop_options good = {100, 100, 1, NULL, false};
  CHECK(ext_desktop_create(&good, &second) == EXT_DESKTOP_LIMIT);
  pid_t pid;
  char *missing[] = {"no-such-program", NULL}, *directory[] = {"/tmp", NULL}, *broken[] = {"=x", NULL};
  CHECK(ext_desktop_launch(d, missing, env, &pid) == EXT_DESKTOP_UNAVAILABLE && errno == ENOENT);
  CHECK(ext_desktop_launch(d, directory, env, &pid) == EXT_DESKTOP_UNAVAILABLE && errno == EACCES);
  CHECK(ext_desktop_launch(d, directory, broken, &pid) == EXT_DESKTOP_INVALID);
  CHECK(ext_desktop_destroy(d, 1000) == EXT_DESKTOP_OK);
  CHECK(access(path("wayland-0"), F_OK) && errno == ENOENT);
}

static void test_windows(void) {
  create(800, 600, 2, true);
  ext_desktop_window red = open_window("red", "ffff0000", "400", "300", "animate", NULL);
  CHECK(logged("red", "env DISPLAY=(unset)"));
  CHECK(logged("red", "env WAYLAND_DISPLAY=wayland-0") && logged("red", "env DBUS_SESSION_BUS_ADDRESS=(unset)"));
  CHECK(logged("red", "env KEEP=yes") && logged("red", "bounds 800 600"));
  ext_desktop_window green = open_window("green", "ff00ff00", "500", "400", NULL, NULL);
  CHECK(red.id != green.id && red.bounds.width == 400 && green.bounds.height == 400);

  /* The desktop shows green on top, and red's own capture is still red under it. */
  int x = (green.bounds.x + 10) * 2, y = (green.bounds.y + 10) * 2;
  UNTIL(shown(x, y) == 0xff00ff00);
  CHECK(captured(red.id, (green.bounds.x - red.bounds.x + 10) * 2, 100) == 0xffff0000);
  ext_desktop_image image;
  CHECK(ext_desktop_capture_window(d, red.id, 1 << 24, &image) == EXT_DESKTOP_OK && image.width == 800 && image.height == 600);
  free(image.pixels);
  CHECK(ext_desktop_capture_window(d, red.id, 800 * 600 - 1, &image) == EXT_DESKTOP_LIMIT);
  CHECK(ext_desktop_capture_window(d, 999, 1 << 24, &image) == EXT_DESKTOP_STALE);

  /* Red keeps drawing while it is behind green. */
  clear("red");
  UNTIL(strstr(slurp("red"), "frames"));
  CHECK(ext_desktop_destroy(d, 1000) == EXT_DESKTOP_OK);
}

static void test_input(void) {
  create(800, 600, 1, true);
  ext_desktop_window red = open_window("red", "ffff0000", "400", "300", NULL, NULL);
  ext_desktop_window green = open_window("green", "ff00ff00", "400", "300", NULL, NULL);
  UNTIL(logged("green", "focus"));

  /* Moving over a window that is behind another reaches it and leaves the focus alone. */
  clear("red"), clear("green");
  CHECK(ext_desktop_move(d, red.id, 50, 60) == EXT_DESKTOP_OK);
  UNTIL(logged("red", "enter 50 60"));
  ext_desktop_window windows[2];
  CHECK(ext_desktop_windows(d, windows, 2) == 2 && windows[0].id == green.id && windows[0].focused);
  CHECK(!*slurp("green"));

  /* Text goes to the window it names, not the one that had focus. */
  const char *text = "Hello, wörld — ñ 漢字 😀 {}|~\nsecond line 0123456789 ABCDEFGHIJKLMNOPQRSTUVWXYZ abcdefghijklmnopqrstuvwxyz";
  CHECK(ext_desktop_text(d, red.id, text) == EXT_DESKTOP_OK);
  UNTIL(typed("red", text));
  CHECK(!strstr(slurp("green"), "text") && !strstr(slurp("green"), "key"));
  CHECK(ext_desktop_text(d, red.id, "") == EXT_DESKTOP_INVALID && ext_desktop_text(d, red.id, "\x1b") == EXT_DESKTOP_INVALID);
  CHECK(ext_desktop_text(d, red.id, "\xff") == EXT_DESKTOP_INVALID && ext_desktop_text(d, red.id, "\xe6\xbc") == EXT_DESKTOP_INVALID);

  /* A long text arrives whole. */
  clear("red");
  static char longer[20001];
  for (int i = 0; i < 20000; i++) longer[i] = (char)('!' + i % 94);
  CHECK(ext_desktop_text(d, red.id, longer) == EXT_DESKTOP_OK);
  UNTIL(typed("red", longer));

  clear("green");
  CHECK(ext_desktop_key(d, green.id, "a", EXT_DESKTOP_CONTROL) == EXT_DESKTOP_OK);
  CHECK(ext_desktop_key(d, green.id, "Enter", 0) == EXT_DESKTOP_OK && ext_desktop_key(d, green.id, "f5", 0) == EXT_DESKTOP_OK);
  CHECK(ext_desktop_key(d, green.id, "?", 0) == EXT_DESKTOP_OK && ext_desktop_key(d, green.id, "pagedown", EXT_DESKTOP_COMMAND) == EXT_DESKTOP_OK);
  UNTIL(logged("green", "key control+a") && logged("green", "key Return") && logged("green", "key F5") &&
        logged("green", "key question") && logged("green", "key command+Next"));
  CHECK(ext_desktop_key(d, green.id, "nonsense", 0) == EXT_DESKTOP_INVALID && ext_desktop_key(d, green.id, "a", 16) == EXT_DESKTOP_INVALID);
  CHECK(ext_desktop_key(d, green.id, "漢", 0) == EXT_DESKTOP_UNSUPPORTED);

  clear("red");
  CHECK(ext_desktop_click(d, red.id, 10, 20, EXT_DESKTOP_RIGHT) == EXT_DESKTOP_OK);
  UNTIL(logged("red", "button 111 1") && logged("red", "button 111 0"));
  CHECK(ext_desktop_windows(d, windows, 2) == 2 && windows[0].id == red.id && windows[0].focused);
  CHECK(ext_desktop_scroll(d, red.id, 10, 20, 0, 45) == EXT_DESKTOP_OK);
  UNTIL(logged("red", "axis 0 45"));
  CHECK(ext_desktop_drag(d, red.id, 10, 20, 110, 220) == EXT_DESKTOP_OK);
  UNTIL(logged("red", "motion 60 120") && logged("red", "motion 110 220") && logged("red", "button 110 0"));
  CHECK(ext_desktop_click(d, red.id, 400, 20, EXT_DESKTOP_LEFT) == EXT_DESKTOP_INVALID);
  CHECK(ext_desktop_click(d, red.id, -1, 20, EXT_DESKTOP_LEFT) == EXT_DESKTOP_INVALID);
  CHECK(ext_desktop_click(d, 999, 1, 1, EXT_DESKTOP_LEFT) == EXT_DESKTOP_STALE);
  CHECK(ext_desktop_destroy(d, 1000) == EXT_DESKTOP_OK);
}

static void test_menu(void) {
  create(800, 600, 1, true);
  ext_desktop_window window = open_window("menu", "ffff0000", "200", "100", "menu", NULL);
  /* Opened near the corner, the menu slides back inside the window, where a capture shows it. */
  CHECK(ext_desktop_click(d, window.id, 190, 90, EXT_DESKTOP_LEFT) == EXT_DESKTOP_OK);
  UNTIL(logged("menu", "popup 160 70"));
  UNTIL(captured(window.id, 170, 80) == 0xff0000ff);
  CHECK(captured(window.id, 10, 10) == 0xffff0000);
  CHECK(ext_desktop_click(d, window.id, 165, 75, EXT_DESKTOP_LEFT) == EXT_DESKTOP_OK);
  UNTIL(logged("menu", "menu enter 5 5") && logged("menu", "menu button 110 1"));
  CHECK(ext_desktop_destroy(d, 1000) == EXT_DESKTOP_OK);
}

static void test_events(void) {
  create(800, 600, 1, true);
  static ext_desktop_event events[600];
  uint64_t cursor;
  bool dropped;
  unsigned window_kinds = EXT_DESKTOP_WINDOW_OPENED | EXT_DESKTOP_WINDOW_CLOSED | EXT_DESKTOP_WINDOW_MOVED | EXT_DESKTOP_WINDOW_FOCUSED;
  /* The first frame damages everything. */
  UNTIL(ext_desktop_events(d, 0, EXT_DESKTOP_DAMAGE, events, 600, &cursor, &dropped) == 1);
  CHECK(events[0].region_count == 1 && events[0].regions[0].width == 800 && events[0].regions[0].height == 600);
  ext_desktop_window window = open_window("one", "ffff0000", "200", "100", NULL, NULL);
  CHECK(ext_desktop_events(d, 0, window_kinds, events, 600, &cursor, &dropped) == 2 && !dropped);
  CHECK(events[0].kind == EXT_DESKTOP_WINDOW_OPENED && events[0].window == window.id && events[0].bounds.width == 200);
  CHECK(events[1].kind == EXT_DESKTOP_WINDOW_FOCUSED);
  CHECK(ext_desktop_events(d, 0, window_kinds, events, 1, &cursor, &dropped) == 1 && cursor == events[0].sequence);
  CHECK(ext_desktop_events(d, cursor, window_kinds, events, 1, &cursor, &dropped) == 1 && events[0].kind == EXT_DESKTOP_WINDOW_FOCUSED);

  /* The window's area is damaged when it appears. */
  bool covered = false;
  for (double limit = seconds() + 5; !covered && seconds() < limit; ext_desktop_dispatch(d, 10)) {
    size_t n = ext_desktop_events(d, 0, EXT_DESKTOP_DAMAGE, events, 600, &cursor, &dropped);
    for (size_t i = 0; i < n; i++)
      for (int r = 0; r < events[i].region_count; r++) {
        ext_desktop_box b = events[i].regions[r], w = window.bounds;
        if (b.x == w.x && b.y == w.y && b.width == w.width && b.height == w.height) covered = true;
      }
  }
  CHECK(covered);

  ext_desktop_window full = open_window("full", "ff00ff00", "200", "100", "maximize", NULL);
  CHECK(full.bounds.x == 0 && full.bounds.y == 0 && full.bounds.width == 800 && full.bounds.height == 600);
  uint64_t before = cursor;
  kill(full.pid, SIGKILL);
  ext_desktop_window left[2];
  UNTIL(ext_desktop_windows(d, left, 2) == 1);
  CHECK(left[0].id == window.id && left[0].focused); /* the focus falls back */
  size_t n = ext_desktop_events(d, before, EXT_DESKTOP_WINDOW_CLOSED, events, 600, &cursor, &dropped);
  CHECK(n == 1 && events[0].window == full.id);

  /* A cursor older than the damage still held says so, and window events are not lost to it. */
  open_window("busy", "ff0000ff", "100", "100", "animate", NULL);
  for (double limit = seconds() + 20; !dropped && seconds() < limit; ext_desktop_dispatch(d, 10))
    ext_desktop_events(d, 1, EXT_DESKTOP_DAMAGE, events, 1, &cursor, &dropped);
  CHECK(dropped);
  CHECK(ext_desktop_events(d, 1, window_kinds, events, 600, &cursor, &dropped) > 0 && !dropped);
  CHECK(ext_desktop_destroy(d, 1000) == EXT_DESKTOP_OK);
}

static void test_isolation(void) {
  create(400, 300, 1, true);
  ext_desktop_window ours = open_window("ours", "ffff0000", "200", "100", "stubborn", "orphan");
  UNTIL(strstr(slurp("ours"), "orphan "));
  pid_t orphan = atoi(strstr(slurp("ours"), "orphan ") + 7);

  /* A program of the same user that the desktop did not start is refused, though it has the path.
   * scripts/linux-desktop.sh starts it, since any program this test starts would be a descendant. */
  const char *outside = getenv("EXT_DESKTOP_OUTSIDER");
  if (outside) {
    FILE *f = fopen(outside, "w"); /* the outsider waits for this and connects to dir */
    CHECK(f && fprintf(f, "%s\n", dir) > 0 && !fclose(f));
    UNTIL(logged("outsider", "refused"));
  }

  CHECK(alive(ours.pid) && alive(orphan));
  double began = seconds();
  CHECK(ext_desktop_destroy(d, 300) == EXT_DESKTOP_OK);
  CHECK(!alive(ours.pid) && !alive(orphan) && seconds() - began < 3);

  /* Without a socket each program has its one connection. */
  create(400, 300, 1, false);
  ext_desktop_window window = open_window("handed", "ff00ff00", "200", "100", NULL, NULL);
  CHECK(logged("handed", "env XDG_RUNTIME_DIR=(unset)"));
  CHECK(captured(window.id, 5, 5) == 0xff00ff00 && ext_desktop_text(d, window.id, "ok") == EXT_DESKTOP_OK);
  UNTIL(typed("handed", "ok"));
  CHECK(ext_desktop_destroy(d, 1000) == EXT_DESKTOP_OK);
}

/* A program nobody here wrote: it draws with its own renderer and reads the keymap its own way. */
static void test_terminal(void) {
  if (access("/usr/bin/foot", X_OK)) {
    printf("foot is not installed: skipped\n");
    return;
  }
  create(800, 600, 1.5, true);
  char script[256];
  snprintf(script, sizeof script, "read -r line; printf 'text %%s\\n' \"$line\" >%s; exec sleep 60", path("foot"));
  char *argv[] = {"foot", "--config=/dev/null", "sh", "-c", script, NULL};
  char *const terminal[] = {"PATH=/usr/bin:/bin", "HOME=/tmp", "LC_ALL=C.UTF-8", NULL};
  pid_t pid;
  CHECK(ext_desktop_launch(d, argv, terminal, &pid) == EXT_DESKTOP_OK);
  ext_desktop_window window;
  UNTIL(ext_desktop_windows(d, &window, 1) == 1);
  CHECK(window.pid == pid);
  const char *line = "grüße 漢字 {}|~ \"quoted\" $HOME";
  CHECK(ext_desktop_text(d, window.id, line) == EXT_DESKTOP_OK && ext_desktop_key(d, window.id, "enter", 0) == EXT_DESKTOP_OK);
  UNTIL(typed("foot", line));
  /* The echoed line is in the capture: more than the background's one colour. */
  ext_desktop_image image;
  CHECK(ext_desktop_capture_window(d, window.id, 1 << 24, &image) == EXT_DESKTOP_OK);
  int marks = 0;
  for (int i = 0; i < image.width * image.height; i++) marks += memcmp(image.pixels + 4 * i, image.pixels, 4) != 0;
  CHECK(marks > 200);
  free(image.pixels);
  CHECK(ext_desktop_destroy(d, 1000) == EXT_DESKTOP_OK);
}

static void create_x11(double scale) {
  ext_desktop_options options = {800, 600, scale, dir, true};
  CHECK(ext_desktop_create(&options, &d) == EXT_DESKTOP_OK);
}
static ext_desktop_window open_x11(const char *name, const char *color, const char *mode) {
  ext_desktop_window windows[8];
  size_t before = ext_desktop_windows(d, windows, 8);
  pid_t pid;
  char *argv[] = {(char *)x11_program, path(name), (char *)color, "400", "300", (char *)mode, NULL};
  CHECK(ext_desktop_launch(d, argv, env, &pid) == EXT_DESKTOP_OK);
  UNTIL(ext_desktop_windows(d, windows, 8) == before + 1);
  CHECK(windows[0].pid == pid && windows[0].focused && windows[0].process_start_id[0]);
  return windows[0];
}
static ext_desktop_box bounds(uint64_t id) {
  ext_desktop_window windows[8];
  size_t n = ext_desktop_windows(d, windows, 8);
  for (size_t i = 0; i < n; i++) if (windows[i].id == id) return windows[i].bounds;
  return (ext_desktop_box){0};
}
static int x_servers(void) {
  FILE *f = popen("pgrep -xc Xwayland -P $PPID", "r"); /* this process's own */
  int n = -1;
  CHECK(f && fscanf(f, "%d", &n) == 1);
  pclose(f);
  return n;
}

static void test_x11(void) {
  create_x11(2);
  ext_desktop_window wayland = open_window("wayland", "ff00ff00", "400", "300", NULL, NULL);
  CHECK(strstr(slurp("wayland"), "env DISPLAY=:") && x_servers() == 0); /* the first X11 program starts it */
  ext_desktop_window red = open_x11("xred", "ff0000", NULL), blue = open_x11("xblue", "0000ff", NULL);
  CHECK(x_servers() == 1 && logged("xred", "screen 800 600"));
  CHECK(red.bounds.width == 400 && red.bounds.height == 300 && blue.bounds.x != red.bounds.x);

  /* Drawn where it says it is, and captured alone while blue covers it. */
  UNTIL(shown((blue.bounds.x + 10) * 2, (blue.bounds.y + 10) * 2) == 0xff0000ff);
  CHECK(captured(red.id, 799, 599) == 0xffff0000 && captured(red.id, 200, 200) == 0xffff0000);

  /* Input goes to the window it names, across both kinds. */
  clear("xred"), clear("xblue");
  CHECK(ext_desktop_move(d, red.id, 50, 60) == EXT_DESKTOP_OK);
  UNTIL(logged("xred", "enter 50 60") || logged("xred", "motion 50 60"));
  CHECK(!strstr(slurp("xblue"), "motion"));
  const char *plain = "Hello, X11!\n{}|~ 0123456789 ABCXYZ", *text = "wörld ñ 漢字 😀 mixed";
  for (int round = 0; round < 5; round++) {
    clear("xred"), clear("xblue"), clear("wayland");
    CHECK(ext_desktop_text(d, red.id, plain) == EXT_DESKTOP_OK && ext_desktop_text(d, blue.id, text) == EXT_DESKTOP_OK);
    CHECK(ext_desktop_text(d, wayland.id, text) == EXT_DESKTOP_OK && ext_desktop_text(d, red.id, "z") == EXT_DESKTOP_OK);
    UNTIL(strstr(slurp("xred"), "text z\n") && typed("xblue", text) && typed("wayland", text));
    char want[128];
    snprintf(want, sizeof want, "%sz", plain);
    CHECK(typed("xred", want));
  }
  static char longer[5001];
  for (int i = 0; i < 5000; i++) longer[i] = (char)('!' + i % 94);
  clear("xblue");
  CHECK(ext_desktop_text(d, blue.id, longer) == EXT_DESKTOP_OK);
  UNTIL(typed("xblue", longer));
  clear("xblue");
  CHECK(ext_desktop_key(d, blue.id, "a", EXT_DESKTOP_CONTROL) == EXT_DESKTOP_OK && ext_desktop_key(d, blue.id, "f5", 0) == EXT_DESKTOP_OK);
  UNTIL(logged("xblue", "key control+a") && logged("xblue", "key F5"));

  clear("xred");
  CHECK(ext_desktop_click(d, red.id, 10, 20, EXT_DESKTOP_RIGHT) == EXT_DESKTOP_OK);
  UNTIL(logged("xred", "button 3 1") && logged("xred", "button 3 0"));
  CHECK(ext_desktop_scroll(d, red.id, 10, 20, 0, 45) == EXT_DESKTOP_OK);
  UNTIL(logged("xred", "button 5 1"));
  CHECK(ext_desktop_drag(d, red.id, 10, 20, 110, 220) == EXT_DESKTOP_OK);
  UNTIL(logged("xred", "motion 60 120") && logged("xred", "motion 110 220") && logged("xred", "button 1 0"));

  /* It may move itself, stay inside the desktop, cover it, and go back. */
  CHECK(ext_desktop_key(d, red.id, "f2", 0) == EXT_DESKTOP_OK);
  UNTIL(bounds(red.id).x == 300 && bounds(red.id).y == 200 && bounds(red.id).width == 150 && bounds(red.id).height == 90);
  CHECK(ext_desktop_key(d, red.id, "f3", 0) == EXT_DESKTOP_OK);
  UNTIL(bounds(red.id).x == 0 && bounds(red.id).width == 800 && bounds(red.id).height == 600 && logged("xred", "size 800 600"));
  CHECK(ext_desktop_key(d, red.id, "f3", 0) == EXT_DESKTOP_OK);
  UNTIL(bounds(red.id).x == 300 && bounds(red.id).width == 150);

  /* A menu is a window above the others that takes no focus from its owner. */
  ext_desktop_window owner = open_x11("xmenu", "ffffff", "menu"), windows[8];
  size_t before = ext_desktop_windows(d, windows, 8);
  CHECK(ext_desktop_click(d, owner.id, 380, 290, EXT_DESKTOP_LEFT) == EXT_DESKTOP_OK);
  UNTIL(ext_desktop_windows(d, windows, 8) == before + 1);
  ext_desktop_window menu = windows[0];
  CHECK(menu.pid == owner.pid && !menu.focused && windows[1].id == owner.id && windows[1].focused);
  CHECK(menu.bounds.x == owner.bounds.x + 380 && menu.bounds.y == owner.bounds.y + 290 && menu.bounds.width == 120);
  CHECK(ext_desktop_key(d, owner.id, "down", 0) == EXT_DESKTOP_OK); /* raises the owner, under its menu */
  UNTIL(shown((menu.bounds.x + 5) * 2, (menu.bounds.y + 5) * 2) == 0xff0000ff && captured(menu.id, 5, 5) == 0xff0000ff);
  clear("xmenu");
  CHECK(ext_desktop_key(d, menu.id, "up", 0) == EXT_DESKTOP_OK);
  UNTIL(logged("xmenu", "key Up"));
  CHECK(ext_desktop_click(d, menu.id, 5, 6, EXT_DESKTOP_LEFT) == EXT_DESKTOP_OK);
  UNTIL(logged("xmenu", "menu button 1 1") && ext_desktop_windows(d, windows, 8) == before);
  CHECK(ext_desktop_click(d, menu.id, 5, 6, EXT_DESKTOP_LEFT) == EXT_DESKTOP_STALE);

  /* Losing the X server closes its windows and nothing else. */
  CHECK(!system("pkill -KILL -x Xwayland -P $PPID"));
  UNTIL(ext_desktop_windows(d, windows, 8) == 1);
  CHECK(windows[0].id == wayland.id && windows[0].focused);
  CHECK(ext_desktop_destroy(d, 1000) == EXT_DESKTOP_OK && x_servers() == 0);

  /* An X11 program that ignores the request to stop is killed, and so is its server. */
  create_x11(1);
  ext_desktop_window stubborn = open_x11("xstubborn", "ff0000", "stubborn");
  double began = seconds();
  CHECK(ext_desktop_destroy(d, 300) == EXT_DESKTOP_OK && !alive(stubborn.pid) && x_servers() == 0 && seconds() - began < 3);
}

static void test_xterm(void) {
  if (access("/usr/bin/xterm", X_OK)) {
    printf("xterm is not installed: skipped\n");
    return;
  }
  create_x11(1);
  char script[256];
  snprintf(script, sizeof script, "read -r line; printf 'text %%s\\n' \"$line\" >%s; exec sleep 60", path("xterm"));
  char *argv[] = {"xterm", "-u8", "-e", "sh", "-c", script, NULL};
  char *const terminal[] = {"PATH=/usr/bin:/bin", "HOME=/tmp", "LC_ALL=C.UTF-8", NULL};
  pid_t pid;
  CHECK(ext_desktop_launch(d, argv, terminal, &pid) == EXT_DESKTOP_OK);
  ext_desktop_window window;
  UNTIL(ext_desktop_windows(d, &window, 1) == 1);
  CHECK(window.pid == pid);
  const char *line = "grüße 漢字 {}|~ \"quoted\" $HOME";
  CHECK(ext_desktop_text(d, window.id, line) == EXT_DESKTOP_OK && ext_desktop_key(d, window.id, "enter", 0) == EXT_DESKTOP_OK);
  UNTIL(typed("xterm", line));
  CHECK(ext_desktop_destroy(d, 1000) == EXT_DESKTOP_OK);
}

int main(int argc, char **argv) {
  CHECK((argc == 3 || argc == 4) && mkdtemp(dir)); /* CLIENT X11 [TEST] */
  program = argv[1], x11_program = argv[2];
  struct { const char *name; void (*run)(void); } tests[] = {
      {"options", test_options}, {"windows", test_windows}, {"input", test_input},
      {"menu", test_menu}, {"events", test_events}, {"isolation", test_isolation}, {"terminal", test_terminal},
      {"x11", test_x11}, {"xterm", test_xterm}};
  bool ran = false;
  for (size_t i = 0; i < sizeof tests / sizeof *tests; i++) {
    if (argc == 4 && strcmp(argv[3], tests[i].name)) continue;
    double began = seconds();
    ran = true;
    tests[i].run();
    printf("%s ok %.1fs\n", tests[i].name, seconds() - began);
    fflush(stdout);
  }
  CHECK(ran);
  char command[128];
  snprintf(command, sizeof command, "rm -rf %s", dir);
  return system(command) ? 1 : 0;
}
