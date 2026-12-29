#define _GNU_SOURCE
#include "internal.h"

#include <linux/input-event-codes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <wlr/types/wlr_compositor.h>

/* Every operation points the seat at one window and sends its events in the same turn of the event
 * loop, so no client can move the focus in between. */

static const struct wlr_keyboard_impl keyboard_impl = {.name = "ext-desktop"};

bool ext_desktop_input_init(ext_desktop *d) {
  if (!(d->xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS))) return false;
  struct xkb_rule_names names = {.rules = "evdev", .model = "pc105", .layout = "us"};
  if (!(d->keymap = xkb_keymap_new_from_names(d->xkb, &names, XKB_KEYMAP_COMPILE_NO_FLAGS))) return false;
  if (!(d->seat = wlr_seat_create(d->display, "seat0"))) return false;
  wlr_keyboard_init(&d->keyboard, &keyboard_impl, keyboard_impl.name);
  wlr_keyboard_set_repeat_info(&d->keyboard, 0, 0); /* a key held by a slow turn must not repeat */
  if (!wlr_keyboard_set_keymap(&d->keyboard, d->keymap)) return false;
  wlr_seat_set_capabilities(d->seat, WL_SEAT_CAPABILITY_POINTER | WL_SEAT_CAPABILITY_KEYBOARD);
  wlr_seat_set_keyboard(d->seat, &d->keyboard);
  return true;
}

void ext_desktop_input_finish(ext_desktop *d) {
  if (d->keyboard.impl) wlr_keyboard_finish(&d->keyboard);
  if (d->keymap) xkb_keymap_unref(d->keymap);
  if (d->xkb) xkb_context_unref(d->xkb);
}

static uint32_t now(void) { return (uint32_t)ext_desktop_now_ms(); }

/* Runs the event loop for a while in the middle of an operation. Windows may be gone afterwards. */
static void settle(ext_desktop *d, int ms) {
  int64_t end = ext_desktop_now_ms() + ms, left;
  while (wl_display_flush_clients(d->display), (left = end - ext_desktop_now_ms()) > 0)
    if (wl_event_loop_dispatch(d->loop, (int)left) < 0) return;
}

/* Pointer. */

static ext_desktop_status target(ext_desktop *d, uint64_t id, double x, double y, struct window **out) {
  if (!(*out = ext_desktop_find(d, id))) return EXT_DESKTOP_STALE;
  if (!(x >= 0 && y >= 0 && x < (*out)->bounds.width && y < (*out)->bounds.height)) return EXT_DESKTOP_INVALID;
  return EXT_DESKTOP_OK;
}

static void point(ext_desktop *d, struct window *w, double x, double y) {
  double sx, sy;
  struct wlr_surface *surface;
  if (w->x11) {
    ext_desktop_x11_put_on_top(w);
    surface = wlr_surface_surface_at(ext_desktop_surface(w), x, y, &sx, &sy);
  } else {
    struct wlr_xdg_surface *base = w->toplevel->base;
    surface = wlr_xdg_surface_surface_at(base, x + base->geometry.x, y + base->geometry.y, &sx, &sy);
  }
  if (surface) {
    wlr_seat_pointer_notify_enter(d->seat, surface, sx, sy);
    wlr_seat_pointer_notify_motion(d->seat, now(), sx, sy);
  } else {
    wlr_seat_pointer_notify_clear_focus(d->seat);
  }
  wlr_seat_pointer_notify_frame(d->seat);
  if (w->x11) ext_desktop_x11_wait_pointer(w, x, y);
}

/* w is NULL when the window went away during a drag. */
static void press(ext_desktop *d, struct window *w, ext_desktop_button button, bool down) {
  static const uint32_t codes[] = {BTN_LEFT, BTN_RIGHT, BTN_MIDDLE};
  wlr_seat_pointer_notify_button(d->seat, now(), codes[button], down ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED);
  wlr_seat_pointer_notify_frame(d->seat);
  if (w && w->x11) ext_desktop_x11_wait_button(w, button, down);
}

ext_desktop_status ext_desktop_move(ext_desktop *d, uint64_t id, double x, double y) {
  struct window *w;
  ext_desktop_status status = target(d, id, x, y, &w);
  if (status) return status;
  point(d, w, x, y);
  wl_display_flush_clients(d->display);
  return EXT_DESKTOP_OK;
}

ext_desktop_status ext_desktop_click(ext_desktop *d, uint64_t id, double x, double y, ext_desktop_button button) {
  struct window *w;
  if ((unsigned)button > EXT_DESKTOP_MIDDLE) return EXT_DESKTOP_INVALID;
  ext_desktop_status status = target(d, id, x, y, &w);
  if (status) return status;
  ext_desktop_focus(d, w);
  point(d, w, x, y);
  press(d, w, button, true);
  press(d, w, button, false);
  wl_display_flush_clients(d->display);
  return EXT_DESKTOP_OK;
}

ext_desktop_status ext_desktop_drag(ext_desktop *d, uint64_t id, double x, double y, double end_x, double end_y) {
  enum { STEPS = 16 };
  struct window *w;
  ext_desktop_status status = target(d, id, end_x, end_y, &w);
  if (!status) status = target(d, id, x, y, &w);
  if (status) return status;
  ext_desktop_focus(d, w);
  point(d, w, x, y);
  press(d, w, EXT_DESKTOP_LEFT, true);
  /* The program has to see the press before it can start a drag, so the moves are spread out. */
  for (int i = 1; i <= STEPS; i++) {
    settle(d, 8);
    if (!(w = ext_desktop_find(d, id))) {
      status = EXT_DESKTOP_STALE;
      break;
    }
    point(d, w, x + (end_x - x) * i / STEPS, y + (end_y - y) * i / STEPS);
  }
  settle(d, 8);
  press(d, ext_desktop_find(d, id), EXT_DESKTOP_LEFT, false);
  wl_display_flush_clients(d->display);
  return status;
}

ext_desktop_status ext_desktop_scroll(ext_desktop *d, uint64_t id, double x, double y, double dx, double dy) {
  struct window *w;
  if (!isfinite(dx) || !isfinite(dy) || fabs(dx) > 1000000 || fabs(dy) > 1000000) return EXT_DESKTOP_INVALID;
  ext_desktop_status status = target(d, id, x, y, &w);
  if (status) return status;
  point(d, w, x, y);
  if (dx) wlr_seat_pointer_notify_axis(d->seat, now(), WL_POINTER_AXIS_HORIZONTAL_SCROLL, dx, 0, WL_POINTER_AXIS_SOURCE_CONTINUOUS, WL_POINTER_AXIS_RELATIVE_DIRECTION_IDENTICAL);
  if (dy) wlr_seat_pointer_notify_axis(d->seat, now(), WL_POINTER_AXIS_VERTICAL_SCROLL, dy, 0, WL_POINTER_AXIS_SOURCE_CONTINUOUS, WL_POINTER_AXIS_RELATIVE_DIRECTION_IDENTICAL);
  wlr_seat_pointer_notify_frame(d->seat);
  if (w->x11) { /* a scroll leaves nothing to wait for, so the pointer steps aside and back after it */
    point(d, w, x >= 1 ? x - 1 : x + 1, y);
    point(d, w, x, y);
  }
  wl_display_flush_clients(d->display);
  return EXT_DESKTOP_OK;
}

/* Keyboard. */

/* Gives the window the keyboard. An X11 menu holds no focus and reads the keys of its program's
 * window, or its own when no X11 window has them. */
static void take_keyboard(ext_desktop *d, struct window *w) {
  ext_desktop_focus(d, w);
  if (w->popup && !(d->focused && d->focused->x11))
    wlr_seat_keyboard_notify_enter(d->seat, ext_desktop_surface(w), NULL, 0, &d->keyboard.modifiers);
  if (w->x11 && !w->popup) ext_desktop_x11_wait_focus(w);
}

static void key(ext_desktop *d, uint32_t code, bool down) {
  wlr_seat_keyboard_notify_key(d->seat, now(), code, down ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED);
}

/* An X server drops input beyond the few hundred events its queue holds, so text for an X11 window
 * waits for the server after this many characters. */
#define X11_BURST 64

/* Presses and releases a key. With wait, returns once an X11 window's server has handled it, which
 * every operation asks of its last one. */
static void tap(ext_desktop *d, struct window *w, uint32_t code, bool wait) {
  key(d, code, true);
  if (wait && w->x11) ext_desktop_x11_wait_key(w, code, true);
  key(d, code, false);
  if (wait && w->x11) ext_desktop_x11_wait_key(w, code, false);
}

/* Keys that hold a character on a common keyboard. Text borrows them, because some toolkits treat
 * the code of a key like Escape by its position whatever the keymap says. */
static uint32_t text_code(int slot) {
  static const uint32_t ranges[][2] = {{KEY_1, KEY_EQUAL}, {KEY_Q, KEY_RIGHTBRACE}, {KEY_A, KEY_GRAVE}, {KEY_BACKSLASH, KEY_SLASH}};
  for (size_t i = 0; i < 4; i++) {
    int size = (int)(ranges[i][1] - ranges[i][0]) + 1;
    if (slot < size) return ranges[i][0] + (uint32_t)slot;
    slot -= size;
  }
  return 0;
}
#define TEXT_SLOTS 47
#define X11_KEYMAP_MS 100

/* A keymap whose text keys type the given characters, unshifted. An X server refuses one that holds
 * nothing else, so for X11 it is the desktop's own with those keys replaced. */
static struct xkb_keymap *text_keymap(ext_desktop *d, const uint32_t *runes, int count, bool x11) {
  char *source = NULL;
  size_t size = 0;
  FILE *f = open_memstream(&source, &size);
  if (!f) return NULL;
  if (x11) {
    fputs("xkb_keymap {\nxkb_keycodes { include \"evdev+aliases(qwerty)\" };\nxkb_types { include \"complete\" };\n"
          "xkb_compatibility { include \"complete\" };\nxkb_symbols {\ninclude \"pc+us+inet(evdev)\"\n", f);
  } else {
    fputs("xkb_keymap {\nxkb_keycodes \"ext\" {\nminimum = 8;\nmaximum = 255;\n", f);
    for (int i = 0; i < count; i++) fprintf(f, "<%s> = %u;\n", xkb_keymap_key_get_name(d->keymap, text_code(i) + 8), text_code(i) + 8);
    fputs("};\nxkb_types \"ext\" { include \"complete\" };\nxkb_compatibility \"ext\" { include \"complete\" };\nxkb_symbols \"ext\" {\n", f);
  }
  for (int i = 0; i < count; i++) {
    fprintf(f, "replace key <%s> { [ ", xkb_keymap_key_get_name(d->keymap, text_code(i) + 8));
    if (runes[i] == '\n') fputs("Return", f);
    else if (runes[i] == '\t') fputs("Tab", f);
    else fprintf(f, "U%04X", runes[i]);
    fputs(" ] };\n", f);
  }
  fputs("};\n};\n", f);
  struct xkb_keymap *keymap = fclose(f) ? NULL : xkb_keymap_new_from_string(d->xkb, source, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
  free(source);
  return keymap;
}

/* Decodes UTF-8, refusing what is not well formed. */
static uint32_t *decode(const char *text, size_t *count, ext_desktop_status *status) {
  const unsigned char *s = (const unsigned char *)text;
  size_t size = strlen(text), n = 0;
  uint32_t *runes = malloc((size ? size : 1) * sizeof *runes);
  *status = runes ? EXT_DESKTOP_INVALID : EXT_DESKTOP_LIMIT;
  if (!runes) return NULL;
  for (size_t i = 0; i < size;) {
    int more = s[i] < 0x80 ? 0 : s[i] >= 0xc2 && s[i] < 0xe0 ? 1 : s[i] >= 0xe0 && s[i] < 0xf0 ? 2 : s[i] >= 0xf0 && s[i] < 0xf5 ? 3 : -1;
    static const uint32_t least[] = {0, 0x80, 0x800, 0x10000};
    if (more < 0) goto bad;
    uint32_t rune = more ? s[i] & (0x3fu >> more) : s[i];
    for (int k = 1; k <= more; k++) {
      if ((s[i + k] & 0xc0) != 0x80) goto bad; /* also stops at the end */
      rune = rune << 6 | (s[i + k] & 0x3f);
    }
    if (rune < least[more] || rune > 0x10ffff || (rune >= 0xd800 && rune < 0xe000)) goto bad;
    if ((rune < 0x20 && rune != '\n' && rune != '\t') || (rune >= 0x7f && rune < 0xa0)) goto bad;
    runes[n++] = rune;
    i += (size_t)more + 1;
  }
  if (!n) goto bad;
  if (n > EXT_DESKTOP_MAX_TEXT_RUNES) {
    *status = EXT_DESKTOP_LIMIT;
    goto bad;
  }
  *count = n;
  *status = EXT_DESKTOP_OK;
  return runes;
bad:
  free(runes);
  return NULL;
}

static ext_desktop_status type(ext_desktop *d, uint64_t id, const uint32_t *runes, size_t count) {
  ext_desktop_status status = EXT_DESKTOP_OK;
  for (size_t at = 0; at < count && !status;) {
    /* The longest run whose distinct characters fit the text keys. */
    uint32_t distinct[TEXT_SLOTS];
    int slots = 0;
    size_t end = at;
    for (; end < count && end - at < 1024; end++) {
      int i = 0;
      while (i < slots && distinct[i] != runes[end]) i++;
      if (i == slots) {
        if (slots == TEXT_SLOTS) break;
        distinct[slots++] = runes[end];
      }
    }
    struct window *w = ext_desktop_find(d, id);
    struct xkb_keymap *keymap = w ? text_keymap(d, distinct, slots, w->x11) : NULL;
    if (!w) status = EXT_DESKTOP_STALE;
    else if (!keymap || !wlr_keyboard_set_keymap(&d->keyboard, keymap)) status = EXT_DESKTOP_UNAVAILABLE;
    if (keymap) xkb_keymap_unref(keymap);
    if (status) break;
    take_keyboard(d, w);
    for (; at < end; at++) {
      int i = 0;
      while (distinct[i] != runes[at]) i++;
      tap(d, w, text_code(i), at + 1 == end || at % X11_BURST == 0);
    }
    /* Let the program read before there is more. An X11 program looks the characters up in the X
     * server's current keymap when it reads the keys, so that has to stay for a while. */
    if (w->x11) settle(d, X11_KEYMAP_MS);
    else if (at < count) settle(d, 4);
  }
  wlr_keyboard_set_keymap(&d->keyboard, d->keymap);
  wl_display_flush_clients(d->display);
  return status;
}

static xkb_keysym_t key_symbol(const char *name) {
  static const struct { const char *name; xkb_keysym_t symbol; } names[] = {
      {"enter", XKB_KEY_Return}, {"esc", XKB_KEY_Escape}, {"space", XKB_KEY_space}, {"backspace", XKB_KEY_BackSpace},
      {"del", XKB_KEY_Delete}, {"arrowleft", XKB_KEY_Left}, {"arrowright", XKB_KEY_Right}, {"arrowup", XKB_KEY_Up},
      {"arrowdown", XKB_KEY_Down}, {"pageup", XKB_KEY_Prior}, {"page_up", XKB_KEY_Prior}, {"pagedown", XKB_KEY_Next},
      {"page_down", XKB_KEY_Next}, {"left", XKB_KEY_Left}, {"right", XKB_KEY_Right}, {"up", XKB_KEY_Up}, {"down", XKB_KEY_Down},
  };
  for (size_t i = 0; i < sizeof names / sizeof *names; i++)
    if (!strcasecmp(names[i].name, name)) return names[i].symbol;
  size_t count;
  ext_desktop_status status;
  uint32_t *runes = decode(name, &count, &status);
  xkb_keysym_t symbol = runes && count == 1 ? xkb_utf32_to_keysym(runes[0]) : xkb_keysym_from_name(name, XKB_KEYSYM_CASE_INSENSITIVE);
  free(runes);
  return symbol;
}

/* Finds the key that gives symbol, preferring no modifier, then Shift. X11 has no key codes above
 * 255, where the keymap repeats a few characters. */
static bool find_key(struct xkb_keymap *keymap, xkb_keysym_t symbol, uint32_t *code, bool *shift) {
  for (xkb_level_index_t level = 0; level < 2; level++)
    for (xkb_keycode_t k = xkb_keymap_min_keycode(keymap); k <= 255 && k <= xkb_keymap_max_keycode(keymap); k++) {
      const xkb_keysym_t *symbols;
      if (level >= xkb_keymap_num_levels_for_key(keymap, k, 0) ||
          xkb_keymap_key_get_syms_by_level(keymap, k, 0, level, &symbols) != 1 || symbols[0] != symbol)
        continue;
      *code = k - 8;
      *shift = level == 1;
      return true;
    }
  return false;
}

/* Presses a key of the desktop's own keymap with the modifiers held around it. */
static void chord(ext_desktop *d, struct window *w, uint32_t code, unsigned modifiers, bool wait) {
  static const struct { unsigned bit; uint32_t code; const char *name; } mods[] = {
      {EXT_DESKTOP_SHIFT, KEY_LEFTSHIFT, XKB_MOD_NAME_SHIFT}, {EXT_DESKTOP_CONTROL, KEY_LEFTCTRL, XKB_MOD_NAME_CTRL},
      {EXT_DESKTOP_ALT, KEY_LEFTALT, XKB_MOD_NAME_ALT}, {EXT_DESKTOP_COMMAND, KEY_LEFTMETA, XKB_MOD_NAME_LOGO}};
  uint32_t mask = 0;
  for (int i = 0; i < 4; i++) {
    if (!(modifiers & mods[i].bit)) continue;
    mask |= 1u << xkb_keymap_mod_get_index(d->keymap, mods[i].name);
    key(d, mods[i].code, true);
    wlr_seat_keyboard_notify_modifiers(d->seat, &(struct wlr_keyboard_modifiers){.depressed = mask});
  }
  tap(d, w, code, wait);
  for (int i = 3; i >= 0; i--) {
    if (!(modifiers & mods[i].bit)) continue;
    mask &= ~(1u << xkb_keymap_mod_get_index(d->keymap, mods[i].name));
    key(d, mods[i].code, false);
    wlr_seat_keyboard_notify_modifiers(d->seat, &(struct wlr_keyboard_modifiers){.depressed = mask});
  }
}

static bool rune_key(ext_desktop *d, uint32_t rune, uint32_t *code, bool *shift) {
  xkb_keysym_t symbol = rune == '\n' ? XKB_KEY_Return : rune == '\t' ? XKB_KEY_Tab : xkb_utf32_to_keysym(rune);
  return find_key(d->keymap, symbol, code, shift);
}

/* Whether the desktop's own keymap has every character. */
static bool plain(ext_desktop *d, const uint32_t *runes, size_t count) {
  uint32_t code;
  bool shift;
  for (size_t i = 0; i < count; i++) if (!rune_key(d, runes[i], &code, &shift)) return false;
  return true;
}

/* Types what plain allows, which spares an X11 program a change of keymap. */
static ext_desktop_status type_plain(ext_desktop *d, uint64_t id, const uint32_t *runes, size_t count) {
  for (size_t at = 0; at < count;) {
    struct window *w = ext_desktop_find(d, id);
    if (!w) return EXT_DESKTOP_STALE;
    take_keyboard(d, w);
    for (size_t end = count - at > 512 ? at + 512 : count; at < end; at++) {
      uint32_t code;
      bool shift;
      if (!rune_key(d, runes[at], &code, &shift)) return EXT_DESKTOP_UNSUPPORTED;
      chord(d, w, code, shift ? EXT_DESKTOP_SHIFT : 0, at + 1 == end || at % X11_BURST == 0);
    }
    if (at < count) settle(d, 4);
  }
  return EXT_DESKTOP_OK;
}

ext_desktop_status ext_desktop_text(ext_desktop *d, uint64_t id, const char *text) {
  size_t count;
  ext_desktop_status status;
  uint32_t *runes = decode(text, &count, &status);
  if (!runes) return status;
  struct window *w = ext_desktop_find(d, id);
  if (!w) status = EXT_DESKTOP_STALE;
  else status = w->x11 && plain(d, runes, count) ? type_plain(d, id, runes, count) : type(d, id, runes, count);
  free(runes);
  return status;
}

ext_desktop_status ext_desktop_key(ext_desktop *d, uint64_t id, const char *name, unsigned modifiers) {
  uint32_t code;
  bool shift;
  xkb_keysym_t symbol = key_symbol(name);
  if (modifiers & ~15u || symbol == XKB_KEY_NoSymbol) return EXT_DESKTOP_INVALID;
  struct window *w = ext_desktop_find(d, id);
  if (!w) return EXT_DESKTOP_STALE;
  if (!find_key(d->keymap, symbol, &code, &shift)) return EXT_DESKTOP_UNSUPPORTED;
  take_keyboard(d, w);
  chord(d, w, code, modifiers | (shift ? EXT_DESKTOP_SHIFT : 0), true);
  wl_display_flush_clients(d->display);
  return EXT_DESKTOP_OK;
}
