/* A Wayland program for the compositor's tests: one window of one colour that writes what it
 * receives to a file, a line for each event.
 *
 *   client LOG COLOR WIDTH HEIGHT [stubborn|orphan|animate|menu]...
 *
 * stubborn ignores SIGTERM. orphan leaves a process of its own session behind. animate redraws on
 * every frame callback and logs the count. menu opens a popup when it is clicked. */
#define _GNU_SOURCE
#include "xdg-shell-client-protocol.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

static FILE *out;
static struct wl_display *display;
static struct wl_compositor *compositor;
static struct wl_shm *shm;
static struct xdg_wm_base *shell;
static struct wl_seat *seat;
static struct wl_surface *surface, *menu_surface;
static struct xdg_surface *xdg;
static struct xkb_context *xkb;
static struct xkb_state *state;
static uint32_t color;
static int width, height, frames;
static bool animate, menu, drawn;

static struct wl_buffer *solid(int w, int h, uint32_t argb) {
  int size = w * h * 4, fd = memfd_create("buffer", MFD_CLOEXEC);
  if (fd < 0 || ftruncate(fd, size)) abort();
  uint32_t *data = mmap(NULL, (size_t)size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  for (int i = 0; i < w * h; i++) data[i] = argb;
  munmap(data, (size_t)size);
  struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, size);
  struct wl_buffer *buffer = wl_shm_pool_create_buffer(pool, 0, w, h, w * 4, WL_SHM_FORMAT_ARGB8888);
  wl_shm_pool_destroy(pool);
  close(fd);
  return buffer;
}

static const struct wl_callback_listener frame_listener;
static void draw(void) {
  wl_surface_attach(surface, solid(width, height, color), 0, 0);
  wl_surface_damage(surface, 0, 0, width, height);
  if (animate) wl_callback_add_listener(wl_surface_frame(surface), &frame_listener, NULL);
  wl_surface_commit(surface);
  drawn = true;
}
static void frame_done(void *data, struct wl_callback *callback, uint32_t time) {
  wl_callback_destroy(callback);
  if (++frames % 5 == 0) fprintf(out, "frames %d\n", frames);
  draw();
}
static const struct wl_callback_listener frame_listener = {frame_done};

static void menu_configure(void *data, struct xdg_surface *s, uint32_t serial) {
  xdg_surface_ack_configure(s, serial);
  wl_surface_attach(menu_surface, solid(40, 30, 0xff0000ff), 0, 0);
  wl_surface_commit(menu_surface);
}
static const struct xdg_surface_listener menu_listener = {menu_configure};
static void popup_configure(void *data, struct xdg_popup *p, int32_t x, int32_t y, int32_t w, int32_t h) {
  fprintf(out, "popup %d %d\n", x, y);
}
static void popup_done(void *data, struct xdg_popup *p) {}
static void popup_repositioned(void *data, struct xdg_popup *p, uint32_t token) {}
static const struct xdg_popup_listener popup_listener = {popup_configure, popup_done, popup_repositioned};
static void open_menu(int x, int y) {
  struct xdg_positioner *at = xdg_wm_base_create_positioner(shell);
  xdg_positioner_set_size(at, 40, 30);
  xdg_positioner_set_anchor_rect(at, x, y, 1, 1);
  xdg_positioner_set_anchor(at, XDG_POSITIONER_ANCHOR_BOTTOM_RIGHT);
  xdg_positioner_set_gravity(at, XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT);
  xdg_positioner_set_constraint_adjustment(at, XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_X | XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_Y);
  menu_surface = wl_compositor_create_surface(compositor);
  struct xdg_surface *s = xdg_wm_base_get_xdg_surface(shell, menu_surface);
  xdg_surface_add_listener(s, &menu_listener, NULL);
  xdg_popup_add_listener(xdg_surface_get_popup(s, xdg, at), &popup_listener, NULL);
  wl_surface_commit(menu_surface);
}

static const char *where(struct wl_surface *s) { return s && s == menu_surface ? "menu " : ""; }
static const char *over = "";
static double at_x, at_y;
static void p_enter(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *s, wl_fixed_t x, wl_fixed_t y) {
  over = where(s);
  at_x = wl_fixed_to_double(x), at_y = wl_fixed_to_double(y);
  fprintf(out, "%senter %g %g\n", over, at_x, at_y);
}
static void p_leave(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *s) { fprintf(out, "leave\n"); }
static void p_motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y) {
  at_x = wl_fixed_to_double(x), at_y = wl_fixed_to_double(y);
  fprintf(out, "%smotion %g %g\n", over, at_x, at_y);
}
static void p_button(void *d, struct wl_pointer *p, uint32_t serial, uint32_t t, uint32_t button, uint32_t down) {
  fprintf(out, "%sbutton %x %u\n", over, button, down);
  if (menu && down && !*over) open_menu((int)at_x, (int)at_y);
}
static void p_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t axis, wl_fixed_t v) {
  fprintf(out, "axis %u %g\n", axis, wl_fixed_to_double(v));
}
static void p_frame(void *d, struct wl_pointer *p) {}
static void p_source(void *d, struct wl_pointer *p, uint32_t s) {}
static void p_stop(void *d, struct wl_pointer *p, uint32_t t, uint32_t a) {}
static void p_discrete(void *d, struct wl_pointer *p, uint32_t a, int32_t v) {}
static const struct wl_pointer_listener pointer_listener = {
    .enter = p_enter, .leave = p_leave, .motion = p_motion, .button = p_button, .axis = p_axis,
    .frame = p_frame, .axis_source = p_source, .axis_stop = p_stop, .axis_discrete = p_discrete};

static void k_keymap(void *d, struct wl_keyboard *k, uint32_t format, int fd, uint32_t size) {
  char *text = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
  struct xkb_keymap *keymap = xkb_keymap_new_from_string(xkb, text, XKB_KEYMAP_FORMAT_TEXT_V1, 0);
  if (state) xkb_state_unref(state);
  state = xkb_state_new(keymap);
  xkb_keymap_unref(keymap);
  munmap(text, size);
  close(fd);
}
static void k_enter(void *d, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s, struct wl_array *keys) { fprintf(out, "focus\n"); }
static void k_leave(void *d, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s) { fprintf(out, "blur\n"); }
static void k_key(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t t, uint32_t key, uint32_t down) {
  if (!down) return;
  char name[64], text[64];
  xkb_keysym_get_name(xkb_state_key_get_one_sym(state, key + 8), name, sizeof name);
  xkb_state_key_get_utf8(state, key + 8, text, sizeof text);
  bool control = xkb_state_mod_name_is_active(state, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0;
  bool super = xkb_state_mod_name_is_active(state, XKB_MOD_NAME_LOGO, XKB_STATE_MODS_EFFECTIVE) > 0;
  fprintf(out, "key %s%s%s\n", control ? "control+" : "", super ? "command+" : "", name);
  if ((unsigned char)text[0] >= 0x20 && !control) fprintf(out, "text %s\n", text);
}
static void k_modifiers(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t a, uint32_t b, uint32_t c, uint32_t group) {
  xkb_state_update_mask(state, a, b, c, 0, 0, group);
}
static void k_repeat(void *d, struct wl_keyboard *k, int32_t rate, int32_t delay) {}
static const struct wl_keyboard_listener keyboard_listener = {k_keymap, k_enter, k_leave, k_key, k_modifiers, k_repeat};

static void configure(void *data, struct xdg_surface *s, uint32_t serial) {
  xdg_surface_ack_configure(s, serial);
  if (!drawn) draw();
}
static const struct xdg_surface_listener surface_listener = {configure};
static void t_configure(void *data, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *states) {
  if (w > 0 && h > 0 && (w != width || h != height)) width = w, height = h, drawn = false;
}
static void t_close(void *data, struct xdg_toplevel *t) {}
static void t_bounds(void *data, struct xdg_toplevel *t, int32_t w, int32_t h) { fprintf(out, "bounds %d %d\n", w, h); }
static void t_caps(void *data, struct xdg_toplevel *t, struct wl_array *c) {}
static const struct xdg_toplevel_listener toplevel_listener = {t_configure, t_close, t_bounds, t_caps};
static void ping(void *data, struct xdg_wm_base *s, uint32_t serial) { xdg_wm_base_pong(s, serial); }
static const struct xdg_wm_base_listener shell_listener = {ping};

static void global(void *data, struct wl_registry *r, uint32_t name, const char *interface, uint32_t version) {
  if (!strcmp(interface, "wl_compositor")) compositor = wl_registry_bind(r, name, &wl_compositor_interface, 4);
  if (!strcmp(interface, "wl_shm")) shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
  if (!strcmp(interface, "wl_seat")) seat = wl_registry_bind(r, name, &wl_seat_interface, 5);
  if (!strcmp(interface, "xdg_wm_base")) {
    shell = wl_registry_bind(r, name, &xdg_wm_base_interface, 5);
    xdg_wm_base_add_listener(shell, &shell_listener, NULL);
  }
}
static void global_remove(void *data, struct wl_registry *r, uint32_t name) {}
static const struct wl_registry_listener registry_listener = {global, global_remove};

int main(int argc, char **argv) {
  /* Appending, so that the test can empty the file between checks. */
  if (argc < 5 || (unlink(argv[1]), !(out = fopen(argv[1], "a")))) return 2;
  setvbuf(out, NULL, _IOLBF, 0);
  color = (uint32_t)strtoul(argv[2], NULL, 16);
  width = atoi(argv[3]), height = atoi(argv[4]);
  bool maximize = false;
  for (int i = 5; i < argc; i++) {
    if (!strcmp(argv[i], "stubborn")) signal(SIGTERM, SIG_IGN);
    if (!strcmp(argv[i], "animate")) animate = true;
    if (!strcmp(argv[i], "menu")) menu = true;
    if (!strcmp(argv[i], "maximize")) maximize = true;
    if (!strcmp(argv[i], "orphan") && !fork()) {
      setsid();
      signal(SIGTERM, SIG_IGN);
      if (fork()) _exit(0);
      fprintf(out, "orphan %d\n", (int)getpid());
      for (;;) pause();
    }
  }
  const char *names[] = {"DISPLAY", "WAYLAND_DISPLAY", "XDG_RUNTIME_DIR", "DBUS_SESSION_BUS_ADDRESS", "KEEP"};
  for (int i = 0; i < 5; i++) fprintf(out, "env %s=%s\n", names[i], getenv(names[i]) ? getenv(names[i]) : "(unset)");
  if (!(display = wl_display_connect(NULL))) {
    fprintf(out, "unreachable\n");
    return 1;
  }
  xkb = xkb_context_new(0);
  wl_registry_add_listener(wl_display_get_registry(display), &registry_listener, NULL);
  if (wl_display_roundtrip(display) < 0 || !compositor || !shm || !seat || !shell) {
    fprintf(out, "refused\n");
    return 1;
  }
  wl_pointer_add_listener(wl_seat_get_pointer(seat), &pointer_listener, NULL);
  wl_keyboard_add_listener(wl_seat_get_keyboard(seat), &keyboard_listener, NULL);
  surface = wl_compositor_create_surface(compositor);
  xdg = xdg_wm_base_get_xdg_surface(shell, surface);
  xdg_surface_add_listener(xdg, &surface_listener, NULL);
  struct xdg_toplevel *toplevel = xdg_surface_get_toplevel(xdg);
  xdg_toplevel_add_listener(toplevel, &toplevel_listener, NULL);
  xdg_toplevel_set_title(toplevel, "Ext\ttest \xc3\xa9");
  if (maximize) xdg_toplevel_set_maximized(toplevel);
  wl_surface_commit(surface);
  while (wl_display_dispatch(display) >= 0) {}
  fprintf(out, "disconnected\n");
  if (signal(SIGTERM, SIG_IGN) == SIG_IGN) for (;;) pause(); /* stubborn */
  return 0;
}
