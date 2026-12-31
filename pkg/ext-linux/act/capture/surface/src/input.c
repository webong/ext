#include "internal.h"

#include <X11/XKBlib.h>
#include <X11/extensions/XTest.h>
#include <X11/keysym.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* The checks and the events they are for happen while no other program can change the display. */
static ext_x11_status take(ext_x11 *x, const ext_x11_window *window, bool keyboard) {
  XWindowAttributes a;
  Window found, focus, root, child;
  int revert, left, top, inside_x, inside_y;
  unsigned mask;
  XkbStateRec state;
  char keys[32];
  XGrabServer(x->display);
  ext_x11_status status = x11_find(x, window, &found, &a);
  if (status) return status;
  XGetInputFocus(x->display, &focus, &revert);
  if (a.map_state != IsViewable || !x11_inside(x, focus, found)) return EXT_X11_NOT_FOCUSED;
  if (XkbGetState(x->display, XkbUseCoreKbd, &state)) return EXT_X11_UNAVAILABLE;
  if (state.base_mods || state.latched_mods) return EXT_X11_BUSY;
  if (!keyboard) { /* the keyboard's state doesn't have a button whose release still waits; see aim */
    if (!XQueryPointer(x->display, x->root, &root, &child, &left, &top, &inside_x, &inside_y, &mask)) return EXT_X11_UNAVAILABLE;
    return state.ptr_buttons || mask & (Button1Mask | Button2Mask | Button3Mask | Button4Mask | Button5Mask) ? EXT_X11_BUSY : EXT_X11_OK;
  }
  XQueryKeymap(x->display, keys);
  for (int i = 0; i < 32; i++) if (keys[i]) return EXT_X11_BUSY;
  /* A menu or a lock screen takes the keys of the window that has the focus, and shows it only this way. */
  if (XGrabKeyboard(x->display, x->root, False, GrabModeAsync, GrabModeAsync, CurrentTime) != GrabSuccess) return EXT_X11_BUSY;
  XUngrabKeyboard(x->display, CurrentTime);
  return EXT_X11_OK;
}
static ext_x11_status give_back(ext_x11 *x, ext_x11_status status) {
  XUngrabServer(x->display);
  XSync(x->display, False);
  return status;
}

/* Pointer. */

/* Puts the pointer on a point of the window, when nothing covers the window there. */
static ext_x11_status point(ext_x11 *x, const ext_x11_window *window, int32_t at_x, int32_t at_y) {
  Window at = x->root, child, root;
  int left, top, inside_x, inside_y, rx = window->x + at_x, ry = window->y + at_y;
  unsigned mask;
  Window found;
  XWindowAttributes a;
  bool hit = false;
  if (x11_find(x, window, &found, &a)) return EXT_X11_STALE;
  while (XTranslateCoordinates(x->display, x->root, at, rx, ry, &left, &top, &child) && child) {
    hit |= child == found;
    at = child;
  }
  if (!hit) return EXT_X11_NOT_FOCUSED;
  XTestFakeMotionEvent(x->display, -1, rx, ry, CurrentTime);
  if (!XQueryPointer(x->display, x->root, &root, &child, &left, &top, &inside_x, &inside_y, &mask) || left != rx || top != ry)
    return EXT_X11_UNAVAILABLE; /* another program holds it elsewhere */
  return EXT_X11_OK;
}

/* Takes the display and puts the pointer on the point. A window manager lets the pointer stand still after a
 * press until it has looked at it, and what comes meanwhile waits in the server: the button still seems held,
 * or the pointer doesn't move. So this tries again for a while. */
#define STANDSTILL_MS 200
static ext_x11_status aim(ext_x11 *x, const ext_x11_window *window, int32_t at_x, int32_t at_y, int64_t end) {
  int64_t limit = x11_now_ms() + STANDSTILL_MS;
  for (;;) {
    ext_x11_status status = take(x, window, false);
    if (!status) status = point(x, window, at_x, at_y);
    int64_t now = x11_now_ms();
    if ((status != EXT_X11_BUSY && status != EXT_X11_UNAVAILABLE) || now >= limit || now >= end) return status;
    give_back(x, status);
    x11_sleep(5);
  }
}

/* The button to press for what a program is to see, which differs for a left-handed mouse. */
static unsigned physical(ext_x11 *x, unsigned button) {
  unsigned char map[256];
  int count = XGetPointerMapping(x->display, map, sizeof map);
  for (int i = 0; i < count; i++) if (map[i] == button) return (unsigned)i + 1;
  return 0;
}
static ext_x11_status press(ext_x11 *x, unsigned button, int times) {
  if (!(button = physical(x, button))) return EXT_X11_UNSUPPORTED;
  for (int i = 0; i < times; i++) {
    XTestFakeButtonEvent(x->display, button, True, CurrentTime);
    XTestFakeButtonEvent(x->display, button, False, CurrentTime);
  }
  return EXT_X11_OK;
}

static ext_x11_status drag(ext_x11 *x, const ext_x11_window *window, const ext_x11_input *input, int64_t end) {
  enum { STEPS = 16 };
  unsigned button = physical(x, Button1);
  if (!button) return EXT_X11_UNSUPPORTED;
  ext_x11_status status = aim(x, window, input->x, input->y, end);
  if (!status) XTestFakeButtonEvent(x->display, button, True, CurrentTime);
  give_back(x, status);
  if (status) return status;
  /* The program has to see the press before it can start a drag, so the moves are spread out. It has the
   * pointer until the release, wherever the window goes. */
  for (int i = 1; i <= STEPS && !status; i++) {
    x11_sleep(8);
    if (x11_now_ms() >= end) status = EXT_X11_TIMEOUT;
    else XTestFakeMotionEvent(x->display, -1, window->x + input->x + (int)((int64_t)(input->end_x - input->x) * i / STEPS),
                              window->y + input->y + (int)((int64_t)(input->end_y - input->y) * i / STEPS), CurrentTime);
    XSync(x->display, False);
  }
  x11_sleep(8);
  XTestFakeButtonEvent(x->display, button, False, CurrentTime);
  XSync(x->display, False);
  return status;
}

static ext_x11_status pointer(ext_x11 *x, const ext_x11_window *window, const ext_x11_input *input, int64_t end) {
  static const unsigned buttons[] = {[EXT_X11_LEFT] = Button1, [EXT_X11_RIGHT] = Button3, [EXT_X11_MIDDLE] = Button2};
  if (input->x < 0 || input->y < 0 || input->x >= window->width || input->y >= window->height) return EXT_X11_INVALID;
  if (input->kind == EXT_X11_CLICK && (unsigned)input->button > EXT_X11_MIDDLE) return EXT_X11_INVALID;
  if (input->kind == EXT_X11_DRAG) {
    if (input->end_x < 0 || input->end_y < 0 || input->end_x >= window->width || input->end_y >= window->height) return EXT_X11_INVALID;
    return drag(x, window, input, end);
  }
  int64_t right = input->delta_x, up = input->delta_y;
  if (input->kind == EXT_X11_SCROLL && (llabs(right) > EXT_X11_MAX_SCROLL || llabs(up) > EXT_X11_MAX_SCROLL)) return EXT_X11_LIMIT;
  ext_x11_status status = aim(x, window, input->x, input->y, end);
  if (!status && input->kind == EXT_X11_CLICK) status = press(x, buttons[input->button], 1);
  if (input->kind == EXT_X11_SCROLL) {
    if (!status && up) status = press(x, up > 0 ? Button4 : Button5, (int)llabs(up));
    if (!status && right) status = press(x, right > 0 ? 7 : 6, (int)llabs(right));
  }
  return give_back(x, status);
}

/* Keyboard. */

struct key {
  KeyCode code;
  bool shift;
};
struct keyboard {
  ext_x11 *x;
  XkbDescPtr map;
  unsigned locked, group; /* what stays on while keys are pressed: not Caps Lock */
  KeyCode spare[32];      /* keys that give nothing */
  int spares, used;       /* the first used ones have been given a character */
};

static bool keyboard_open(struct keyboard *k, ext_x11 *x) {
  XkbStateRec state;
  *k = (struct keyboard){.x = x};
  if (XkbGetState(x->display, XkbUseCoreKbd, &state) || !(k->map = XkbGetMap(x->display, XkbAllClientInfoMask, XkbUseCoreKbd))) return false;
  k->locked = state.locked_mods & ~(unsigned)LockMask;
  k->group = state.group;
  int low, high, width;
  XDisplayKeycodes(x->display, &low, &high);
  KeySym *symbols = XGetKeyboardMapping(x->display, (KeyCode)low, high - low + 1, &width);
  XModifierKeymap *modifiers = XGetModifierMapping(x->display);
  for (int code = high; symbols && modifiers && code >= low && k->spares < 32; code--) {
    bool empty = true;
    for (int i = 0; i < width; i++) empty &= symbols[(code - low) * width + i] == NoSymbol;
    for (int i = 0; i < 8 * modifiers->max_keypermod; i++) empty &= modifiers->modifiermap[i] != code;
    if (empty) k->spare[k->spares++] = (KeyCode)code;
  }
  if (symbols) XFree(symbols);
  if (modifiers) XFreeModifiermap(modifiers);
  return true;
}
static void keyboard_close(struct keyboard *k) {
  KeySym none[2] = {NoSymbol, NoSymbol};
  for (int i = 0; i < k->used; i++) XChangeKeyboardMapping(k->x->display, k->spare[i], 2, none, 1);
  if (k->map) XkbFreeKeyboard(k->map, 0, True);
  XSync(k->x->display, False);
}

/* The key that gives symbol now, alone or with Shift. */
static bool find_key(struct keyboard *k, KeySym symbol, struct key *key) {
  for (int shift = 0; shift < 2; shift++)
    for (int code = k->map->min_key_code; code <= k->map->max_key_code; code++) {
      unsigned used;
      KeySym got = NoSymbol;
      if (!XkbTranslateKeyCode(k->map, (KeyCode)code, XkbBuildCoreState(k->locked | (shift ? ShiftMask : 0), k->group), &used, &got) || got != symbol) continue;
      *key = (struct key){(KeyCode)code, shift};
      return true;
    }
  return false;
}

/* Presses keys with Caps Lock off, each with Shift when it needs it. */
static void tap(ext_x11 *x, const struct key *keys, size_t count) {
  KeyCode shift = XKeysymToKeycode(x->display, XK_Shift_L);
  XkbStateRec state;
  bool caps = !XkbGetState(x->display, XkbUseCoreKbd, &state) && state.locked_mods & LockMask;
  if (caps) XkbLockModifiers(x->display, XkbUseCoreKbd, LockMask, 0);
  for (size_t i = 0; i < count; i++) {
    if (keys[i].shift) XTestFakeKeyEvent(x->display, shift, True, CurrentTime);
    XTestFakeKeyEvent(x->display, keys[i].code, True, CurrentTime);
    XTestFakeKeyEvent(x->display, keys[i].code, False, CurrentTime);
    if (keys[i].shift) XTestFakeKeyEvent(x->display, shift, False, CurrentTime);
  }
  if (caps) XkbLockModifiers(x->display, XkbUseCoreKbd, LockMask, LockMask);
}

/* The next character of a text, or 0 at its end or at what isn't one that can be typed. */
static uint32_t next_rune(const char **text) {
  const unsigned char *s = (const unsigned char *)*text;
  static const uint32_t least[] = {0, 0x80, 0x800, 0x10000};
  int more = *s < 0x80 ? 0 : *s >= 0xc2 && *s < 0xe0 ? 1 : *s >= 0xe0 && *s < 0xf0 ? 2 : *s >= 0xf0 && *s < 0xf5 ? 3 : -1;
  if (more < 0) return 0;
  uint32_t rune = more ? *s & (0x3fu >> more) : *s;
  for (int i = 1; i <= more; i++) {
    if ((s[i] & 0xc0) != 0x80) return 0;
    rune = rune << 6 | (s[i] & 0x3f);
  }
  if (rune < least[more] || rune > 0x10ffff || (rune >= 0xd800 && rune < 0xe000) || (rune >= 0x7f && rune < 0xa0) ||
      (rune < 0x20 && rune != '\n' && rune != '\t'))
    return 0;
  *text += more + 1;
  return rune;
}
static KeySym rune_symbol(uint32_t rune) {
  return rune == '\n' ? XK_Return : rune == '\t' ? XK_Tab : rune < 0x100 ? rune : 0x01000000 | rune;
}

/* A program looks a character up in the server's keymap when it reads the key, so a key that was given
 * one has to keep it for a while. */
#define KEYMAP_MS 100
#define BURST 64

static ext_x11_status type(struct keyboard *k, const ext_x11_window *window, const char *text, int64_t end) {
  for (const char *c = text; *c;) if (!next_rune(&c)) return EXT_X11_INVALID;
  while (*text) {
    struct key keys[BURST];
    KeySym given[32];
    int count = 0, slots = 0;
    if (x11_now_ms() >= end) return EXT_X11_TIMEOUT;
    while (*text && count < BURST) {
      const char *next = text;
      KeySym symbol = rune_symbol(next_rune(&next));
      if (!find_key(k, symbol, &keys[count])) {
        int slot = 0;
        while (slot < slots && given[slot] != symbol) slot++;
        if (slot == k->spares) break; /* the rest waits for the next burst */
        if (slot == slots) {
          KeySym pair[2] = {symbol, symbol}; /* one alone would stand for its small letter and its capital */
          XChangeKeyboardMapping(k->x->display, k->spare[slot], 2, pair, 1);
          given[slots++] = symbol;
          if (slots > k->used) k->used = slots;
        }
        keys[count] = (struct key){k->spare[slot], false};
      }
      count++;
      text = next;
    }
    if (!count) return EXT_X11_UNSUPPORTED;
    ext_x11_status status = take(k->x, window, true);
    if (!status) tap(k->x, keys, (size_t)count);
    give_back(k->x, status);
    if (status) return status;
    if (slots) x11_sleep(KEYMAP_MS);
  }
  return EXT_X11_OK;
}

static KeySym key_symbol(const char *name) {
  static const struct { const char *name; KeySym symbol; } names[] = {
      {"enter", XK_Return}, {"esc", XK_Escape}, {"space", XK_space}, {"backspace", XK_BackSpace}, {"del", XK_Delete},
      {"left", XK_Left}, {"right", XK_Right}, {"up", XK_Up}, {"down", XK_Down}, {"arrowleft", XK_Left}, {"arrowright", XK_Right},
      {"arrowup", XK_Up}, {"arrowdown", XK_Down}, {"pageup", XK_Prior}, {"page_up", XK_Prior}, {"pagedown", XK_Next}, {"page_down", XK_Next},
  };
  for (size_t i = 0; i < sizeof names / sizeof *names; i++) if (!strcasecmp(names[i].name, name)) return names[i].symbol;
  const char *rest = name;
  uint32_t rune = next_rune(&rest);
  if (rune && !*rest) return rune_symbol(rune);
  KeySym symbol = XStringToKeysym(name);
  char word[32];
  if (symbol != NoSymbol || strlen(name) >= sizeof word) return symbol;
  strcpy(word, name); /* "escape" is Escape, and "f5" F5 */
  for (char *c = word; *c; c++) *c = (char)(c == word ? toupper((unsigned char)*c) : tolower((unsigned char)*c));
  return XStringToKeysym(word);
}

static ext_x11_status chord(struct keyboard *k, const ext_x11_window *window, const char *name, unsigned modifiers) {
  static const struct { unsigned bit; KeySym symbol; } held[] = {
      {EXT_X11_SHIFT, XK_Shift_L}, {EXT_X11_CONTROL, XK_Control_L}, {EXT_X11_ALT, XK_Alt_L}, {EXT_X11_COMMAND, XK_Super_L}};
  Display *d = k->x->display;
  KeyCode codes[4] = {0};
  struct key key;
  KeySym symbol = key_symbol(name);
  if (symbol == NoSymbol || modifiers & ~15u) return EXT_X11_INVALID;
  if (!find_key(k, symbol, &key)) return EXT_X11_UNSUPPORTED;
  if (modifiers & EXT_X11_SHIFT) key.shift = false; /* it is held anyway */
  for (int i = 0; i < 4; i++)
    if (modifiers & held[i].bit && !(codes[i] = XKeysymToKeycode(d, held[i].symbol))) return EXT_X11_UNSUPPORTED;
  ext_x11_status status = take(k->x, window, true);
  if (!status) {
    for (int i = 0; i < 4; i++) if (codes[i]) XTestFakeKeyEvent(d, codes[i], True, CurrentTime);
    tap(k->x, &key, 1);
    for (int i = 3; i >= 0; i--) if (codes[i]) XTestFakeKeyEvent(d, codes[i], False, CurrentTime);
  }
  return give_back(k->x, status);
}

ext_x11_status ext_x11_send(ext_x11 *x, const ext_x11_window *window, const ext_x11_input *input, int64_t within_ms) {
  int64_t end = x11_now_ms() + within_ms;
  ext_x11_status status;
  if (!x->xtest) return EXT_X11_UNSUPPORTED;
  x->failed = false;
  if (input->kind == EXT_X11_TEXT || input->kind == EXT_X11_KEY) {
    struct keyboard k;
    const char *what = input->kind == EXT_X11_TEXT ? input->text : input->key;
    if (!what || !*what) return EXT_X11_INVALID;
    if (keyboard_open(&k, x)) status = input->kind == EXT_X11_TEXT ? type(&k, window, what, end) : chord(&k, window, what, input->modifiers);
    else status = EXT_X11_UNAVAILABLE;
    keyboard_close(&k);
  } else if ((unsigned)input->kind <= EXT_X11_SCROLL) {
    status = pointer(x, window, input, end);
  } else {
    return EXT_X11_INVALID;
  }
  return !status && x->failed ? EXT_X11_UNAVAILABLE : status;
}
