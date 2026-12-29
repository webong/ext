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
  struct wlr_xdg_surface *base = w->toplevel->base;
  double sx, sy;
  struct wlr_surface *surface = wlr_xdg_surface_surface_at(base, x + base->geometry.x, y + base->geometry.y, &sx, &sy);
  if (surface) {
    wlr_seat_pointer_notify_enter(d->seat, surface, sx, sy);
    wlr_seat_pointer_notify_motion(d->seat, now(), sx, sy);
  } else {
    wlr_seat_pointer_notify_clear_focus(d->seat);
  }
  wlr_seat_pointer_notify_frame(d->seat);
}

static void press(ext_desktop *d, uint32_t button, bool down) {
  wlr_seat_pointer_notify_button(d->seat, now(), button, down ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED);
  wlr_seat_pointer_notify_frame(d->seat);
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
  static const uint32_t codes[] = {BTN_LEFT, BTN_RIGHT, BTN_MIDDLE};
  struct window *w;
  if ((unsigned)button > EXT_DESKTOP_MIDDLE) return EXT_DESKTOP_INVALID;
  ext_desktop_status status = target(d, id, x, y, &w);
  if (status) return status;
  ext_desktop_focus(d, w);
  point(d, w, x, y);
  press(d, codes[button], true);
  press(d, codes[button], false);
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
  press(d, BTN_LEFT, true);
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
  press(d, BTN_LEFT, false);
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
  wl_display_flush_clients(d->display);
  return EXT_DESKTOP_OK;
}

/* Keyboard. */

static void key(ext_desktop *d, uint32_t code, bool down) {
  wlr_seat_keyboard_notify_key(d->seat, now(), code, down ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED);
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

/* A keymap whose text keys type the given characters, unshifted. */
static struct xkb_keymap *text_keymap(ext_desktop *d, const uint32_t *runes, int count) {
  char *source = NULL;
  size_t size = 0;
  FILE *f = open_memstream(&source, &size);
  if (!f) return NULL;
  fputs("xkb_keymap {\nxkb_keycodes \"ext\" {\nminimum = 8;\nmaximum = 255;\n", f);
  for (int i = 0; i < count; i++) fprintf(f, "<T%d> = %u;\n", i, text_code(i) + 8);
  fputs("};\nxkb_types \"ext\" { include \"complete\" };\nxkb_compatibility \"ext\" { include \"complete\" };\nxkb_symbols \"ext\" {\n", f);
  for (int i = 0; i < count; i++) {
    if (runes[i] == '\n') fprintf(f, "key <T%d> { [ Return ] };\n", i);
    else if (runes[i] == '\t') fprintf(f, "key <T%d> { [ Tab ] };\n", i);
    else fprintf(f, "key <T%d> { [ U%04X ] };\n", i, runes[i]);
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
    struct xkb_keymap *keymap = text_keymap(d, distinct, slots);
    struct window *w = ext_desktop_find(d, id);
    if (!w) status = EXT_DESKTOP_STALE;
    else if (!keymap || !wlr_keyboard_set_keymap(&d->keyboard, keymap)) status = EXT_DESKTOP_UNAVAILABLE;
    if (keymap) xkb_keymap_unref(keymap);
    if (status) break;
    ext_desktop_focus(d, w);
    for (; at < end; at++) {
      int i = 0;
      while (distinct[i] != runes[at]) i++;
      key(d, text_code(i), true);
      key(d, text_code(i), false);
    }
    if (at < count) settle(d, 4); /* let the program read before there is more */
  }
  wlr_keyboard_set_keymap(&d->keyboard, d->keymap);
  wl_display_flush_clients(d->display);
  return status;
}

ext_desktop_status ext_desktop_text(ext_desktop *d, uint64_t id, const char *text) {
  size_t count;
  ext_desktop_status status;
  uint32_t *runes = decode(text, &count, &status);
  if (!runes) return status;
  status = ext_desktop_find(d, id) ? type(d, id, runes, count) : EXT_DESKTOP_STALE;
  free(runes);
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

/* Finds the key that gives symbol, preferring no modifier, then Shift. */
static bool find_key(struct xkb_keymap *keymap, xkb_keysym_t symbol, uint32_t *code, bool *shift) {
  for (xkb_level_index_t level = 0; level < 2; level++)
    for (xkb_keycode_t k = xkb_keymap_min_keycode(keymap); k <= xkb_keymap_max_keycode(keymap); k++) {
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

ext_desktop_status ext_desktop_key(ext_desktop *d, uint64_t id, const char *name, unsigned modifiers) {
  static const struct { unsigned bit; uint32_t code; const char *name; } mods[] = {
      {EXT_DESKTOP_SHIFT, KEY_LEFTSHIFT, XKB_MOD_NAME_SHIFT}, {EXT_DESKTOP_CONTROL, KEY_LEFTCTRL, XKB_MOD_NAME_CTRL},
      {EXT_DESKTOP_ALT, KEY_LEFTALT, XKB_MOD_NAME_ALT}, {EXT_DESKTOP_COMMAND, KEY_LEFTMETA, XKB_MOD_NAME_LOGO}};
  uint32_t code, mask = 0;
  bool shift;
  xkb_keysym_t symbol = key_symbol(name);
  if (modifiers & ~15u || symbol == XKB_KEY_NoSymbol) return EXT_DESKTOP_INVALID;
  struct window *w = ext_desktop_find(d, id);
  if (!w) return EXT_DESKTOP_STALE;
  if (!find_key(d->keymap, symbol, &code, &shift)) return EXT_DESKTOP_UNSUPPORTED;
  if (shift) modifiers |= EXT_DESKTOP_SHIFT;
  ext_desktop_focus(d, w);
  for (int i = 0; i < 4; i++) {
    if (!(modifiers & mods[i].bit)) continue;
    mask |= 1u << xkb_keymap_mod_get_index(d->keymap, mods[i].name);
    key(d, mods[i].code, true);
    wlr_seat_keyboard_notify_modifiers(d->seat, &(struct wlr_keyboard_modifiers){.depressed = mask});
  }
  key(d, code, true);
  key(d, code, false);
  for (int i = 3; i >= 0; i--) {
    if (!(modifiers & mods[i].bit)) continue;
    mask &= ~(1u << xkb_keymap_mod_get_index(d->keymap, mods[i].name));
    key(d, mods[i].code, false);
    wlr_seat_keyboard_notify_modifiers(d->seat, &(struct wlr_keyboard_modifiers){.depressed = mask});
  }
  wl_display_flush_clients(d->display);
  return EXT_DESKTOP_OK;
}
