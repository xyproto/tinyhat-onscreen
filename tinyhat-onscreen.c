#define _GNU_SOURCE
#include "virtual-keyboard-unstable-v1-protocol.h"
#include "wlr-layer-shell-unstable-v1-protocol.h"
#include "wlr-virtual-pointer-unstable-v1-protocol.h"
#include <SDL3/SDL.h>
#include <cairo.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

enum { IDLE, MENU, KEYS };
enum { RA, RB, RX, RY, NROLES };
enum {
  ACT_BACK = -1,
  ACT_CLOSE = -2,
  ACT_CTRLSPACE = -3,
  ACT_CTRLSPACE2 = -4,
  ACT_LAYOUT = -5,
  ACT_BREAK = -6,
  LATCH_CTRL = -7,
  LATCH_CBM = -8
};

#define SYM(c) (0x1000 + (c))

#define MAXPADS 8
#define MAXITEMS 8
#define MENU_SIZE 460
#define CAP_H 44
#define CAP_GAP 6
#define PAD_EDGE 10
#define DEADZONE 0.22
#define TICK_MS 16

typedef struct {
  SDL_Gamepad *gp;
  SDL_JoystickID id;
  int fd;
  char path[256];
  SDL_GamepadButton role[NROLES];
} pad;

typedef struct {
  int code;
  float w;
} keydef;

typedef struct {
  const keydef *keys;
  int n;
} rowdef;

typedef struct {
  char name[128];
  char exec[512];
  int act;
} item;

enum {
  WIN_MAXIMIZE = 1,
  WIN_FULLSCREEN,
  WIN_TILE_RIGHT,
  WIN_NEXT,
  WIN_CLOSE,
  WIN_PREV,
  WIN_TILE_LEFT,
  WIN_TITLEBARS
};

static const item window_items[] = {{"Maximize", "", WIN_MAXIMIZE},
                                    {"Fullscreen", "", WIN_FULLSCREEN},
                                    {"Lower right", "", WIN_TILE_RIGHT},
                                    {"To next desktop", "", WIN_NEXT},
                                    {"Close", "", WIN_CLOSE},
                                    {"To previous desktop", "", WIN_PREV},
                                    {"Upper left", "", WIN_TILE_LEFT},
                                    {"Title bars", "", WIN_TITLEBARS}};

static const keydef row_game[] = {{ACT_BACK, 4}, {ACT_CLOSE, 4}};
static const keydef row_sym[] = {
    {SYM('@'), 0.78},  {SYM('"'), 0.78}, {SYM('#'), 0.78}, {SYM('$'), 0.78},
    {SYM('%'), 0.78},  {SYM('&'), 0.78}, {SYM('*'), 0.78}, {SYM('|'), 0.78},
    {SYM('\\'), 0.78}, {SYM('~'), 0.78}, {SYM('^'), 0.78}, {SYM('`'), 0.78},
    {SYM('('), 0.78},  {SYM(')'), 0.78}, {SYM('['), 0.78}, {SYM(']'), 0.78},
    {SYM('{'), 0.78},  {SYM('}'), 0.78}, {SYM('<'), 0.78}, {SYM('>'), 0.78}};
static const keydef row_c64[] = {
    {KEY_ESC, 1.4},      {KEY_PAGEUP, 1.4}, {KEY_HOME, 1.4},  {KEY_INSERT, 1.1},
    {LATCH_CBM, 1},      {LATCH_CTRL, 1.1}, {SYM('\\'), 0.9}, {KEY_END, 0.9},
    {KEY_PAGEDOWN, 0.9}, {KEY_F1, 0.9},     {KEY_F3, 0.9},    {KEY_F5, 0.9},
    {KEY_F7, 0.9}};
static const keydef row0[] = {
    {KEY_ESC, 1},   {KEY_1, 1},          {KEY_2, 1}, {KEY_3, 1},
    {KEY_4, 1},     {KEY_5, 1},          {KEY_6, 1}, {KEY_7, 1},
    {KEY_8, 1},     {KEY_9, 1},          {KEY_0, 1}, {KEY_MINUS, 1},
    {KEY_EQUAL, 1}, {KEY_BACKSPACE, 1.6}};
static const keydef row1[] = {
    {KEY_TAB, 1.4},     {KEY_Q, 1}, {KEY_W, 1}, {KEY_E, 1},
    {KEY_R, 1},         {KEY_T, 1}, {KEY_Y, 1}, {KEY_U, 1},
    {KEY_I, 1},         {KEY_O, 1}, {KEY_P, 1}, {KEY_LEFTBRACE, 1},
    {KEY_RIGHTBRACE, 1}};
static const keydef row2[] = {
    {KEY_A, 1},         {KEY_S, 1},          {KEY_D, 1},
    {KEY_F, 1},         {KEY_G, 1},          {KEY_H, 1},
    {KEY_J, 1},         {KEY_K, 1},          {KEY_L, 1},
    {KEY_SEMICOLON, 1}, {KEY_APOSTROPHE, 1}, {KEY_BACKSLASH, 1},
    {KEY_ENTER, 1.6}};
static const keydef row3[] = {
    {KEY_LEFTSHIFT, 1.4}, {KEY_102ND, 1}, {KEY_Z, 1},   {KEY_X, 1},
    {KEY_C, 1},           {KEY_V, 1},     {KEY_B, 1},   {KEY_N, 1},
    {KEY_M, 1},           {KEY_COMMA, 1}, {KEY_DOT, 1}, {KEY_SLASH, 1}};
static const keydef row4[] = {{ACT_LAYOUT, 2.6}, {KEY_SPACE, 6},
                              {KEY_LEFT, 1},     {KEY_UP, 1},
                              {KEY_DOWN, 1},     {KEY_RIGHT, 1}};
static const keydef row4_prog[] = {{ACT_LAYOUT, 2.6}, {ACT_CTRLSPACE, 2.4},
                                   {KEY_SPACE, 3.6},  {ACT_CTRLSPACE2, 2.6},
                                   {KEY_LEFT, 1},     {KEY_UP, 1},
                                   {KEY_DOWN, 1},     {KEY_RIGHT, 1}};
static const keydef row_zx0[] = {{KEY_1, 1}, {KEY_2, 1}, {KEY_3, 1}, {KEY_4, 1},
                                 {KEY_5, 1}, {KEY_6, 1}, {KEY_7, 1}, {KEY_8, 1},
                                 {KEY_9, 1}, {KEY_0, 1}};
static const keydef row_zx1[] = {{KEY_Q, 1}, {KEY_W, 1}, {KEY_E, 1}, {KEY_R, 1},
                                 {KEY_T, 1}, {KEY_Y, 1}, {KEY_U, 1}, {KEY_I, 1},
                                 {KEY_O, 1}, {KEY_P, 1}};
static const keydef row_zx2[] = {
    {KEY_A, 1}, {KEY_S, 1}, {KEY_D, 1}, {KEY_F, 1}, {KEY_G, 1},
    {KEY_H, 1}, {KEY_J, 1}, {KEY_K, 1}, {KEY_L, 1}, {KEY_ENTER, 1.6}};
static const keydef row_zx3[] = {
    {KEY_LEFTSHIFT, 1.9}, {KEY_Z, 1}, {KEY_X, 1}, {KEY_C, 1},       {KEY_V, 1},
    {KEY_B, 1},           {KEY_N, 1}, {KEY_M, 1}, {LATCH_CTRL, 1.9}};
static const keydef row_zx4[] = {
    {ACT_LAYOUT, 2.6}, {KEY_ESC, 1.2},       {KEY_TAB, 1.4}, {KEY_SPACE, 3.4},
    {ACT_BREAK, 1.4},  {KEY_BACKSPACE, 1.4}, {KEY_LEFT, 1},  {KEY_UP, 1},
    {KEY_DOWN, 1},     {KEY_RIGHT, 1}};

#define ROW(r) {r, SDL_arraysize(r)}
static const rowdef rows_normal[] = {ROW(row_game), ROW(row0), ROW(row1),
                                     ROW(row2),     ROW(row3), ROW(row4)};
static const rowdef rows_prog[] = {ROW(row_game), ROW(row_sym), ROW(row0),
                                   ROW(row1),     ROW(row2),    ROW(row3),
                                   ROW(row4_prog)};
static const rowdef rows_c64[] = {ROW(row_game), ROW(row_c64), ROW(row0),
                                  ROW(row1),     ROW(row2),    ROW(row3),
                                  ROW(row4)};
static const rowdef rows_zx[] = {ROW(row_game), ROW(row_zx0), ROW(row_zx1),
                                 ROW(row_zx2),  ROW(row_zx3), ROW(row_zx4)};

static const struct {
  const char *id, *name;
  const rowdef *rows;
  int n;
} layouts[] = {
    {"normal", "Normal", rows_normal, SDL_arraysize(rows_normal)},
    {"programming", "Programming", rows_prog, SDL_arraysize(rows_prog)},
    {"c64", "C64", rows_c64, SDL_arraysize(rows_c64)},
    {"zx", "ZX Spectrum", rows_zx, SDL_arraysize(rows_zx)},
};
static int layout;

static void layout_load(void);

static const char *default_items[] = {
    "tinysurf",         "tinyhat-dosbox", "tinyhat-play",  "tinyhat-mgba",
    "tinyhat-terminal", "tinyhat-files",  "tinyhat-games", "tinyhat-editor"};

static struct wl_display *dpy;
static struct wl_compositor *compositor;
static struct wl_shm *shm;
static struct wl_seat *seat;
static struct zwlr_layer_shell_v1 *layer_shell;
static struct zwlr_virtual_pointer_manager_v1 *pointer_mgr;
static struct zwp_virtual_keyboard_manager_v1 *keyboard_mgr;
static struct zwlr_virtual_pointer_v1 *vpointer;
static struct zwp_virtual_keyboard_v1 *vkeyboard;
static uint32_t compositor_version;

static struct wl_surface *surface;
static struct zwlr_layer_surface_v1 *layer_surface;
static int surf_w, surf_h, surf_scale = 1, configured;

static int mode = IDLE, game_keys, shift_latched, ctrl_latched, cbm_latched;
static int key_row, key_col;
static item items[MAXITEMS];
static int nitems, menu_sel = -1, window_menu;

static struct xkb_context *xkb;
static struct xkb_keymap *keymap;
static struct xkb_state *kstate;

static pad pads[MAXPADS];
static int npads;
static struct {
  pad p;
  int fd, grabbed;
  char path[64];
} keypads[MAXPADS];
static int nkeypads;
static int dpad[4];
static float lx, ly, rx, ry;
static int start_down, back_down, combo, shoulder_down[2], close_pid;
static uint64_t close_at;
static int left_down, right_down, middle_down, chord_role = -1, chord_used;
static uint64_t chord_at;
static double speed_ramp, scroll_acc;
static int shoulder_boost[2];
static uint64_t shoulder_at[2];
static uint64_t repeat_at;
static int repeat_dir = -1;
static int hotplug_pumps;

static int timer_fd = -1, notify_fd = -1, runtime_wd = -1;
static char focus_path[512];
static int focus_pid, focus_game, focus_padkeys;
static int padkey_sent[SDL_GAMEPAD_BUTTON_COUNT], stick_key;
static int extra_key[SDL_GAMEPAD_BUTTON_COUNT];
static uint64_t pad_use_checked;
static int pad_use_cached;

static uint64_t now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

static int row_first(void) { return game_keys ? 0 : 1; }

static int nrows(void) { return layouts[layout].n - row_first(); }

static const keydef *key_at(int r, int c) {
  return &layouts[layout].rows[r].keys[c];
}

static void keymap_load(void) {
  char path[512], line[128] = "";
  const char *cfg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
  if (cfg && *cfg)
    snprintf(path, sizeof path, "%s/tinyhat/keyboard", cfg);
  else
    snprintf(path, sizeof path, "%s/.config/tinyhat/keyboard",
             home ? home : "");
  FILE *f = fopen(path, "r");
  if (f) {
    if (!fgets(line, sizeof line, f))
      line[0] = '\0';
    fclose(f);
  }
  line[strcspn(line, "\r\n")] = '\0';
  struct xkb_rule_names names = {0};
  char *variant = strchr(line, ' ');
  if (variant)
    *variant++ = '\0';
  if (*line) {
    names.layout = line;
    names.variant = variant;
  }
  struct xkb_keymap *k =
      xkb_keymap_new_from_names(xkb, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
  if (!k)
    k = xkb_keymap_new_from_names(xkb, &(struct xkb_rule_names){.layout = "us"},
                                  XKB_KEYMAP_COMPILE_NO_FLAGS);
  if (k) {
    if (keymap)
      xkb_keymap_unref(keymap);
    keymap = k;
  }
}

static void key_label(const keydef *k, char *out, size_t size) {
  int code = k->code;
  static const struct {
    int layout, code;
    const char *label;
  } names[] = {{2, KEY_ESC, "Run/Stop"},
               {2, KEY_PAGEUP, "Restore"},
               {2, KEY_HOME, "Clr/Home"},
               {2, KEY_INSERT, "Inst"},
               {2, LATCH_CBM, "C="},
               {2, LATCH_CTRL, "Ctrl"},
               {2, SYM('\\'), "£"},
               {2, KEY_END, "←"},
               {2, KEY_PAGEDOWN, "↑"},
               {2, KEY_F1, "F1"},
               {2, KEY_F3, "F3"},
               {2, KEY_F5, "F5"},
               {2, KEY_F7, "F7"},
               {3, KEY_LEFTSHIFT, "Caps Shift"},
               {3, LATCH_CTRL, "Symbol Shift"},
               {3, KEY_ESC, "Edit"},
               {3, KEY_TAB, "Extend"},
               {3, KEY_BACKSPACE, "Delete"}};
  for (size_t i = 0; i < SDL_arraysize(names); i++)
    if (names[i].layout == layout && names[i].code == code) {
      snprintf(out, size, "%s", names[i].label);
      return;
    }
  switch (code) {
  case ACT_LAYOUT:
    snprintf(out, size, "⌨ %s", layouts[layout].name);
    return;
  case ACT_BREAK:
    snprintf(out, size, "Break");
    return;
  case ACT_BACK:
    snprintf(out, size, "Back to game");
    return;
  case ACT_CLOSE:
    snprintf(out, size, "Close game");
    return;
  case ACT_CTRLSPACE:
    snprintf(out, size, "Ctrl+Space");
    return;
  case ACT_CTRLSPACE2:
    snprintf(out, size, "2× Ctrl+Space");
    return;
  case KEY_ESC:
    snprintf(out, size, "Esc");
    return;
  case KEY_BACKSPACE:
    snprintf(out, size, "⌫");
    return;
  case KEY_TAB:
    snprintf(out, size, "Tab");
    return;
  case KEY_ENTER:
    snprintf(out, size, "Enter");
    return;
  case KEY_LEFTSHIFT:
    snprintf(out, size, shift_latched ? "SHIFT" : "Shift");
    return;
  case KEY_SPACE:
    snprintf(out, size, "Space");
    return;
  case KEY_LEFT:
    snprintf(out, size, "←");
    return;
  case KEY_UP:
    snprintf(out, size, "↑");
    return;
  case KEY_DOWN:
    snprintf(out, size, "↓");
    return;
  case KEY_RIGHT:
    snprintf(out, size, "→");
    return;
  }
  if (code >= SYM(0)) {
    snprintf(out, size, "%c", code - SYM(0));
    return;
  }
  out[0] = '\0';
  if (!keymap)
    return;
  const xkb_keysym_t *syms;
  int n = xkb_keymap_key_get_syms_by_level(keymap, (xkb_keycode_t)code + 8, 0,
                                           shift_latched ? 1 : 0, &syms);
  if (n <= 0)
    return;
  static const struct {
    const char *name, *text;
  } dead[] = {{"dead_grave", "`"},      {"dead_acute", "´"},
              {"dead_circumflex", "^"}, {"dead_tilde", "~"},
              {"dead_diaeresis", "¨"},  {"dead_cedilla", "¸"},
              {"dead_caron", "ˇ"},      {"dead_abovering", "˚"}};
  char name[64];
  xkb_keysym_get_name(syms[0], name, sizeof name);
  for (size_t i = 0; i < SDL_arraysize(dead); i++)
    if (!strcmp(name, dead[i].name)) {
      snprintf(out, size, "%s", dead[i].text);
      return;
    }
  if (xkb_keysym_to_utf8(syms[0], out, size) <= 1 ||
      (unsigned char)out[0] < 0x20)
    snprintf(out, size, "%s", name);
}

static void buffer_release(void *data, struct wl_buffer *buffer) {
  (void)data;
  wl_buffer_destroy(buffer);
}

static const struct wl_buffer_listener buffer_listener = {.release =
                                                              buffer_release};

static void rounded(cairo_t *cr, double x, double y, double w, double h,
                    double r) {
  cairo_new_sub_path(cr);
  cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0);
  cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
  cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI);
  cairo_arc(cr, x + r, y + r, r, M_PI, 3 * M_PI / 2);
  cairo_close_path(cr);
}

static void text_centered(cairo_t *cr, const char *s, double x, double y,
                          double size, int bold) {
  cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL,
                         bold ? CAIRO_FONT_WEIGHT_BOLD
                              : CAIRO_FONT_WEIGHT_NORMAL);
  cairo_set_font_size(cr, size);
  cairo_text_extents_t e;
  cairo_text_extents(cr, s, &e);
  cairo_move_to(cr, x - e.width / 2 - e.x_bearing,
                y - e.height / 2 - e.y_bearing);
  cairo_show_text(cr, s);
}

static void text_wrapped(cairo_t *cr, const char *s, double x, double y,
                         double size, double maxw) {
  cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL,
                         CAIRO_FONT_WEIGHT_BOLD);
  cairo_set_font_size(cr, size);
  cairo_text_extents_t e;
  cairo_text_extents(cr, s, &e);
  const char *mid = NULL;
  if (e.width > maxw) {
    size_t len = strlen(s);
    for (size_t i = 0; i < len; i++)
      if (s[i] == ' ' && (!mid || labs((long)i - (long)len / 2) <
                                      labs((long)(mid - s) - (long)len / 2)))
        mid = s + i;
  }
  if (!mid) {
    text_centered(cr, s, x, y, size, 1);
    return;
  }
  char first[128];
  snprintf(first, sizeof first, "%.*s", (int)(mid - s), s);
  text_centered(cr, first, x, y - size * 0.62, size, 1);
  text_centered(cr, mid + 1, x, y + size * 0.62, size, 1);
}

static void draw_menu(cairo_t *cr) {
  double c = MENU_SIZE / 2.0, ro = c - 4, ri = 74;
  int n = nitems > 0 ? nitems : 1;
  double step = 2 * M_PI / n;
  for (int i = 0; i < nitems; i++) {
    double a = -M_PI / 2 + i * step;
    cairo_new_path(cr);
    cairo_arc(cr, c, c, ro, a - step / 2, a + step / 2);
    cairo_arc_negative(cr, c, c, ri, a + step / 2, a - step / 2);
    cairo_close_path(cr);
    if (i == menu_sel)
      cairo_set_source_rgba(cr, 0.86, 0.24, 0.31, 0.95);
    else
      cairo_set_source_rgba(cr, 0.08, 0.08, 0.10, 0.90);
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.25);
    cairo_set_line_width(cr, 1.5);
    cairo_stroke(cr);
    double r = (ro + ri) / 2;
    cairo_set_source_rgba(cr, 1, 1, 1, 1);
    text_wrapped(cr, items[i].name, c + cos(a) * r, c + sin(a) * r, 14,
                 2 * r * sin(step / 2) - 16);
  }
  cairo_new_path(cr);
  cairo_arc(cr, c, c, ri - 6, 0, 2 * M_PI);
  cairo_set_source_rgba(cr, 0.08, 0.08, 0.10, 0.88);
  cairo_fill(cr);
  cairo_set_source_rgba(cr, 1, 1, 1, 0.9);
  text_centered(cr, window_menu ? "B Do" : "B Open", c, c - 27, 13, 0);
  text_centered(cr, "A Back", c, c - 9, 13, 0);
  text_centered(cr, window_menu ? "Y Apps" : "Y Window", c, c + 9, 13, 0);
  if (!window_menu)
    text_centered(cr, "X Keys", c, c + 27, 13, 0);
}

static double key_unit(void) {
  double unit = (surf_w - 2.0 * PAD_EDGE) / 15.6;
  return unit > 64 ? 64 : unit;
}

static double row_width(int r, double unit) {
  double w = 0;
  for (int c = 0; c < layouts[layout].rows[r].n; c++)
    w += key_at(r, c)->w * unit;
  return w;
}

static double key_x(int r, int c, double unit) {
  double x = (surf_w - row_width(r, unit)) / 2;
  for (int i = 0; i < c; i++)
    x += key_at(r, i)->w * unit;
  return x;
}

static void draw_keys(cairo_t *cr) {
  double unit = key_unit();
  rounded(cr, 2, 0, surf_w - 4, surf_h, 14);
  cairo_set_source_rgba(cr, 0.08, 0.08, 0.10, 0.92);
  cairo_fill(cr);
  for (int i = 0; i < nrows(); i++) {
    int r = row_first() + i;
    double y = PAD_EDGE + i * (CAP_H + CAP_GAP);
    for (int c = 0; c < layouts[layout].rows[r].n; c++) {
      const keydef *k = key_at(r, c);
      double x = key_x(r, c, unit), w = k->w * unit - CAP_GAP;
      rounded(cr, x + CAP_GAP / 2.0, y, w, CAP_H, 8);
      int on = r == key_row && c == key_col;
      if (on)
        cairo_set_source_rgba(cr, 0.86, 0.24, 0.31, 0.95);
      else if ((k->code == KEY_LEFTSHIFT && shift_latched) ||
               (k->code == LATCH_CTRL && ctrl_latched) ||
               (k->code == LATCH_CBM && cbm_latched))
        cairo_set_source_rgba(cr, 1, 1, 1, 0.35);
      else
        cairo_set_source_rgba(cr, 1, 1, 1, k->code < 0 ? 0.24 : 0.15);
      cairo_fill(cr);
      char label[64];
      key_label(k, label, sizeof label);
      cairo_set_source_rgba(cr, 1, 1, 1, 1);
      double size = strlen(label) > 4 ? 13 : 17;
      cairo_text_extents_t e;
      cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL,
                             k->code < 0 ? CAIRO_FONT_WEIGHT_BOLD
                                         : CAIRO_FONT_WEIGHT_NORMAL);
      cairo_set_font_size(cr, size);
      cairo_text_extents(cr, label, &e);
      if (e.width > w - 8)
        size = size * (w - 8) / e.width;
      text_centered(cr, label, x + CAP_GAP / 2.0 + w / 2, y + CAP_H / 2.0, size,
                    k->code < 0);
    }
  }
}

static void draw(void) {
  if (!surface || !configured || surf_w <= 0 || surf_h <= 0)
    return;
  int w = surf_w * surf_scale, h = surf_h * surf_scale, stride = w * 4,
      size = stride * h;
  int fd = memfd_create("tinyhat-onscreen", MFD_CLOEXEC);
  if (fd < 0)
    return;
  if (ftruncate(fd, size) < 0) {
    close(fd);
    return;
  }
  void *data =
      mmap(NULL, (size_t)size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (data == MAP_FAILED) {
    close(fd);
    return;
  }
  struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, size);
  struct wl_buffer *buffer =
      wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
  wl_shm_pool_destroy(pool);
  close(fd);
  wl_buffer_add_listener(buffer, &buffer_listener, NULL);
  cairo_surface_t *cs = cairo_image_surface_create_for_data(
      data, CAIRO_FORMAT_ARGB32, w, h, stride);
  cairo_t *cr = cairo_create(cs);
  cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
  cairo_paint(cr);
  cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
  cairo_scale(cr, surf_scale, surf_scale);
  if (mode == MENU)
    draw_menu(cr);
  else
    draw_keys(cr);
  cairo_destroy(cr);
  cairo_surface_destroy(cs);
  munmap(data, (size_t)size);
  wl_surface_set_buffer_scale(surface, surf_scale);
  wl_surface_attach(surface, buffer, 0, 0);
  wl_surface_damage_buffer(surface, 0, 0, w, h);
  wl_surface_commit(surface);
}

static void layer_configure(void *data, struct zwlr_layer_surface_v1 *ls,
                            uint32_t serial, uint32_t w, uint32_t h) {
  (void)data;
  zwlr_layer_surface_v1_ack_configure(ls, serial);
  if (w)
    surf_w = (int)w;
  if (h)
    surf_h = (int)h;
  configured = 1;
  draw();
}

static void close_overlay(void);

static void layer_closed(void *data, struct zwlr_layer_surface_v1 *ls) {
  (void)data;
  (void)ls;
  close_overlay();
}

static const struct zwlr_layer_surface_v1_listener layer_listener = {
    .configure = layer_configure, .closed = layer_closed};

static void surface_enter(void *data, struct wl_surface *s,
                          struct wl_output *o) {
  (void)data;
  (void)s;
  (void)o;
}

static void surface_leave(void *data, struct wl_surface *s,
                          struct wl_output *o) {
  (void)data;
  (void)s;
  (void)o;
}

static void surface_scale(void *data, struct wl_surface *s, int32_t factor) {
  (void)data;
  (void)s;
  if (factor > 0 && factor != surf_scale) {
    surf_scale = factor;
    draw();
  }
}

static void surface_transform(void *data, struct wl_surface *s,
                              uint32_t transform) {
  (void)data;
  (void)s;
  (void)transform;
}

static const struct wl_surface_listener surface_listener = {
    .enter = surface_enter,
    .leave = surface_leave,
    .preferred_buffer_scale = surface_scale,
    .preferred_buffer_transform = surface_transform,
};

static void close_overlay(void) {
  if (layer_surface)
    zwlr_layer_surface_v1_destroy(layer_surface);
  if (surface)
    wl_surface_destroy(surface);
  layer_surface = NULL;
  surface = NULL;
  configured = 0;
  mode = IDLE;
  shift_latched = ctrl_latched = cbm_latched = 0;
  repeat_dir = -1;
}

static void open_overlay(int m) {
  if (!layer_shell || !compositor || !shm)
    return;
  close_overlay();
  mode = m;
  surface = wl_compositor_create_surface(compositor);
  if (compositor_version >= 6)
    wl_surface_add_listener(surface, &surface_listener, NULL);
  layer_surface = zwlr_layer_shell_v1_get_layer_surface(
      layer_shell, surface, NULL, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY,
      "tinyhat-onscreen");
  zwlr_layer_surface_v1_add_listener(layer_surface, &layer_listener, NULL);
  zwlr_layer_surface_v1_set_keyboard_interactivity(
      layer_surface, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
  if (m == MENU) {
    surf_w = surf_h = MENU_SIZE;
    zwlr_layer_surface_v1_set_size(layer_surface, MENU_SIZE, MENU_SIZE);
  } else {
    surf_w = 0;
    surf_h = 2 * PAD_EDGE + nrows() * (CAP_H + CAP_GAP) - CAP_GAP;
    zwlr_layer_surface_v1_set_size(layer_surface, 0, (uint32_t)surf_h);
    zwlr_layer_surface_v1_set_anchor(layer_surface,
                                     ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                                         ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
                                         ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    zwlr_layer_surface_v1_set_margin(layer_surface, 0, 8, 8, 8);
  }
  wl_surface_commit(surface);
}

static void open_keys(int in_game) {
  game_keys = in_game;
  keymap_load();
  layout_load();
  key_row = row_first() + (in_game ? 0 : layouts[layout].n > 6 ? 3 : 2);
  key_col = in_game ? 0 : 1;
  open_overlay(KEYS);
}

static void load_item(const char *id) {
  if (nitems >= MAXITEMS)
    return;
  const char *dirs[4];
  char user[512], run[512];
  const char *data = getenv("XDG_DATA_HOME"), *home = getenv("HOME"),
             *rt = getenv("XDG_RUNTIME_DIR");
  if (data && *data)
    snprintf(user, sizeof user, "%s/applications", data);
  else
    snprintf(user, sizeof user, "%s/.local/share/applications",
             home ? home : "");
  snprintf(run, sizeof run, "%s/tinyhat/share/applications",
           rt ? rt : "/nonexistent");
  dirs[0] = user;
  dirs[1] = run;
  dirs[2] = "/usr/local/share/applications";
  dirs[3] = "/usr/share/applications";
  for (size_t d = 0; d < SDL_arraysize(dirs); d++) {
    char path[1024], line[1024];
    snprintf(path, sizeof path, "%s/%s.desktop", dirs[d], id);
    FILE *f = fopen(path, "r");
    if (!f)
      continue;
    item it = {0};
    int in_entry = 0;
    while (fgets(line, sizeof line, f)) {
      line[strcspn(line, "\r\n")] = '\0';
      if (line[0] == '[')
        in_entry = !strcmp(line, "[Desktop Entry]");
      else if (in_entry && !it.name[0] && !strncmp(line, "Name=", 5))
        snprintf(it.name, sizeof it.name, "%s", line + 5);
      else if (in_entry && !it.exec[0] && !strncmp(line, "Exec=", 5)) {
        char *out = it.exec;
        for (const char *p = line + 5; *p && out < it.exec + sizeof it.exec - 1;
             p++) {
          if (p[0] == '%' && p[1]) {
            p++;
            continue;
          }
          *out++ = *p;
        }
        *out = '\0';
      }
    }
    fclose(f);
    if (it.name[0] && it.exec[0])
      items[nitems++] = it;
    return;
  }
}

static void load_items(void) {
  char path[512], line[256];
  const char *cfg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
  window_menu = 0;
  nitems = 0;
  if (cfg && *cfg)
    snprintf(path, sizeof path, "%s/tinyhat/onscreen-menu", cfg);
  else
    snprintf(path, sizeof path, "%s/.config/tinyhat/onscreen-menu",
             home ? home : "");
  FILE *f = fopen(path, "r");
  if (f) {
    while (fgets(line, sizeof line, f)) {
      line[strcspn(line, "\r\n")] = '\0';
      char *id = line;
      while (isspace((unsigned char)*id))
        id++;
      if (*id && *id != '#') {
        char *dot = strstr(id, ".desktop");
        if (dot)
          *dot = '\0';
        load_item(id);
      }
    }
    fclose(f);
  }
  if (!nitems)
    for (size_t i = 0; i < SDL_arraysize(default_items); i++)
      load_item(default_items[i]);
}

static void launch(const char *exec) {
  char cmd[700];
  snprintf(cmd, sizeof cmd, "exec tinyhat-run -l %s", exec);
  pid_t pid = fork();
  if (pid == 0) {
    signal(SIGCHLD, SIG_DFL);
    setsid();
    execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
    _exit(127);
  }
}

static void pointer_button(int button, int down) {
  if (!vpointer)
    return;
  zwlr_virtual_pointer_v1_button(vpointer, (uint32_t)now_ms(), (uint32_t)button,
                                 down ? WL_POINTER_BUTTON_STATE_PRESSED
                                      : WL_POINTER_BUTTON_STATE_RELEASED);
  zwlr_virtual_pointer_v1_frame(vpointer);
}

static void send_key(int code, int down) {
  if (!vkeyboard)
    return;
  zwp_virtual_keyboard_v1_key(vkeyboard, (uint32_t)now_ms(), (uint32_t)code,
                              down ? WL_KEYBOARD_KEY_STATE_PRESSED
                                   : WL_KEYBOARD_KEY_STATE_RELEASED);
  if (kstate && xkb_state_update_key(kstate, (xkb_keycode_t)code + 8,
                                     down ? XKB_KEY_DOWN : XKB_KEY_UP) &
                    (XKB_STATE_MODS_EFFECTIVE | XKB_STATE_LAYOUT_EFFECTIVE))
    zwp_virtual_keyboard_v1_modifiers(
        vkeyboard, xkb_state_serialize_mods(kstate, XKB_STATE_MODS_DEPRESSED),
        xkb_state_serialize_mods(kstate, XKB_STATE_MODS_LATCHED),
        xkb_state_serialize_mods(kstate, XKB_STATE_MODS_LOCKED),
        xkb_state_serialize_layout(kstate, XKB_STATE_LAYOUT_EFFECTIVE));
}

static void tap_key(int code, int shifted) {
  if (shifted)
    send_key(KEY_LEFTSHIFT, 1);
  send_key(code, 1);
  send_key(code, 0);
  if (shifted)
    send_key(KEY_LEFTSHIFT, 0);
}

static int find_sym(xkb_keysym_t want, xkb_keycode_t *code,
                    xkb_mod_mask_t *mask) {
  xkb_keycode_t lo = xkb_keymap_min_keycode(keymap),
                hi = xkb_keymap_max_keycode(keymap);
  for (xkb_level_index_t level = 0; level < 4; level++)
    for (xkb_keycode_t kc = lo < 8 ? 8 : lo; kc <= hi; kc++) {
      const xkb_keysym_t *syms;
      if (level < xkb_keymap_num_levels_for_key(keymap, kc, 0) &&
          xkb_keymap_key_get_syms_by_level(keymap, kc, 0, level, &syms) == 1 &&
          syms[0] == want &&
          xkb_keymap_key_get_mods_for_level(keymap, kc, 0, level, mask, 1) ==
              1) {
        *code = kc;
        return 1;
      }
    }
  return 0;
}

static void send_with_mods(xkb_keycode_t kc, xkb_mod_mask_t mask) {
  xkb_mod_mask_t locked =
      xkb_state_serialize_mods(kstate, XKB_STATE_MODS_LOCKED);
  uint32_t t = (uint32_t)now_ms();
  zwp_virtual_keyboard_v1_modifiers(vkeyboard, mask, 0, locked, 0);
  zwp_virtual_keyboard_v1_key(vkeyboard, t, kc - 8,
                              WL_KEYBOARD_KEY_STATE_PRESSED);
  zwp_virtual_keyboard_v1_key(vkeyboard, t, kc - 8,
                              WL_KEYBOARD_KEY_STATE_RELEASED);
  zwp_virtual_keyboard_v1_modifiers(
      vkeyboard, xkb_state_serialize_mods(kstate, XKB_STATE_MODS_DEPRESSED),
      xkb_state_serialize_mods(kstate, XKB_STATE_MODS_LATCHED), locked,
      xkb_state_serialize_layout(kstate, XKB_STATE_LAYOUT_EFFECTIVE));
}

static void type_symbol(int c) {
  static const struct {
    int c;
    xkb_keysym_t dead;
  } deadkeys[] = {{'~', XKB_KEY_dead_tilde},
                  {'^', XKB_KEY_dead_circumflex},
                  {'`', XKB_KEY_dead_grave},
                  {'\'', XKB_KEY_dead_acute},
                  {'"', XKB_KEY_dead_diaeresis}};
  xkb_keycode_t kc, sp;
  xkb_mod_mask_t mask, spmask;
  if (!vkeyboard || !keymap || !kstate)
    return;
  if (find_sym(xkb_utf32_to_keysym((uint32_t)c), &kc, &mask)) {
    send_with_mods(kc, mask);
    return;
  }
  for (size_t i = 0; i < SDL_arraysize(deadkeys); i++)
    if (deadkeys[i].c == c && find_sym(deadkeys[i].dead, &kc, &mask) &&
        find_sym(XKB_KEY_space, &sp, &spmask)) {
      send_with_mods(kc, mask);
      send_with_mods(sp, spmask);
      return;
    }
}

static void layout_path(char *path, size_t size) {
  const char *cfg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
  if (cfg && *cfg)
    snprintf(path, size, "%s/tinyhat/onscreen-layout", cfg);
  else
    snprintf(path, size, "%s/.config/tinyhat/onscreen-layout",
             home ? home : "");
}

static void layout_load(void) {
  char path[512], line[64] = "";
  layout_path(path, sizeof path);
  FILE *f = fopen(path, "r");
  if (!f)
    return;
  if (!fgets(line, sizeof line, f))
    line[0] = '\0';
  fclose(f);
  line[strcspn(line, "\r\n")] = '\0';
  for (int i = 0; i < (int)SDL_arraysize(layouts); i++)
    if (!strcmp(line, layouts[i].id))
      layout = i;
}

static void layout_save(void) {
  char path[512];
  layout_path(path, sizeof path);
  char *slash = strrchr(path, '/');
  if (slash) {
    *slash = '\0';
    mkdir(path, 0755);
    *slash = '/';
  }
  FILE *f = fopen(path, "w");
  if (f) {
    fprintf(f, "%s\n", layouts[layout].id);
    fclose(f);
  }
}

static void hotkey(int m1, int m2, int m3, int code) {
  int mods[] = {m1, m2, m3};
  for (int i = 0; i < 3; i++)
    if (mods[i])
      send_key(mods[i], 1);
  send_key(code, 1);
  send_key(code, 0);
  for (int i = 2; i >= 0; i--)
    if (mods[i])
      send_key(mods[i], 0);
}

static void window_action(int act) {
  switch (act) {
  case WIN_MAXIMIZE:
    hotkey(KEY_LEFTMETA, 0, 0, KEY_M);
    break;
  case WIN_FULLSCREEN:
    hotkey(KEY_LEFTALT, KEY_LEFTSHIFT, 0, KEY_F);
    break;
  case WIN_TILE_RIGHT:
    hotkey(KEY_LEFTMETA, 0, 0, KEY_RIGHT);
    break;
  case WIN_TILE_LEFT:
    hotkey(KEY_LEFTMETA, 0, 0, KEY_LEFT);
    break;
  case WIN_NEXT:
    hotkey(KEY_LEFTCTRL, KEY_LEFTALT, KEY_LEFTSHIFT, KEY_RIGHT);
    break;
  case WIN_PREV:
    hotkey(KEY_LEFTCTRL, KEY_LEFTALT, KEY_LEFTSHIFT, KEY_LEFT);
    break;
  case WIN_CLOSE:
    hotkey(KEY_LEFTALT, KEY_LEFTSHIFT, 0, KEY_W);
    break;
  case WIN_TITLEBARS:
    hotkey(KEY_LEFTMETA, KEY_LEFTSHIFT, 0, KEY_T);
    break;
  }
}

static void open_window_menu(void) {
  window_menu = 1;
  nitems = (int)SDL_arraysize(window_items);
  memcpy(items, window_items, sizeof window_items);
  menu_sel = -1;
  draw();
}

static void close_game(void) {
  close_overlay();
  wl_display_roundtrip(dpy);
  hotkey(KEY_LEFTALT, KEY_LEFTSHIFT, 0, KEY_W);
  wl_display_flush(dpy);
  close_pid = focus_pid;
  close_at = now_ms() + 2500;
}

static void press_selected_key(void) {
  const keydef *k = key_at(key_row, key_col);
  switch (k->code) {
  case ACT_BACK:
    close_overlay();
    return;
  case ACT_CLOSE:
    close_game();
    return;
  case ACT_CTRLSPACE2:
    hotkey(KEY_LEFTCTRL, 0, 0, KEY_SPACE);
    hotkey(KEY_LEFTCTRL, 0, 0, KEY_SPACE);
    return;
  case ACT_LAYOUT:
    layout = (layout + 1) % (int)SDL_arraysize(layouts);
    layout_save();
    shift_latched = ctrl_latched = cbm_latched = 0;
    key_row = layouts[layout].n - 1;
    key_col = 0;
    open_overlay(KEYS);
    return;
  case LATCH_CTRL:
    ctrl_latched = !ctrl_latched;
    draw();
    return;
  case LATCH_CBM:
    cbm_latched = !cbm_latched;
    draw();
    return;
  case ACT_CTRLSPACE:
    hotkey(KEY_LEFTCTRL, 0, 0, KEY_SPACE);
    return;
  case KEY_LEFTSHIFT:
    shift_latched = !shift_latched;
    draw();
    return;
  }
  if (ctrl_latched)
    send_key(KEY_LEFTCTRL, 1);
  if (cbm_latched)
    send_key(KEY_TAB, 1);
  if (k->code == ACT_BREAK)
    tap_key(KEY_SPACE, 1);
  else if (k->code >= SYM(0))
    type_symbol(k->code - SYM(0));
  else
    tap_key(k->code, shift_latched);
  if (cbm_latched)
    send_key(KEY_TAB, 0);
  if (ctrl_latched)
    send_key(KEY_LEFTCTRL, 0);
  if (shift_latched || ctrl_latched || cbm_latched) {
    shift_latched = ctrl_latched = cbm_latched = 0;
    draw();
  }
}

static void keys_move(int dir) {
  double unit = key_unit();
  if (dir == 0 || dir == 1) {
    int r = key_row + (dir == 0 ? -1 : 1);
    if (r < row_first())
      r = layouts[layout].n - 1;
    if (r >= layouts[layout].n)
      r = row_first();
    double cx =
        key_x(key_row, key_col, unit) + key_at(key_row, key_col)->w * unit / 2;
    int best = 0;
    double bestd = 1e9;
    for (int c = 0; c < layouts[layout].rows[r].n; c++) {
      double d = fabs(key_x(r, c, unit) + key_at(r, c)->w * unit / 2 - cx);
      if (d < bestd) {
        bestd = d;
        best = c;
      }
    }
    key_row = r;
    key_col = best;
  } else {
    key_col += dir == 2 ? -1 : 1;
    if (key_col < 0)
      key_col = layouts[layout].rows[key_row].n - 1;
    if (key_col >= layouts[layout].rows[key_row].n)
      key_col = 0;
  }
  draw();
}

static void menu_aim(float x, float y) {
  if (nitems <= 0 || x * x + y * y < 0.25f)
    return;
  double step = 2 * M_PI / nitems, a = atan2(y, x) + M_PI / 2;
  int sel = (int)lround(a / step) % nitems;
  if (sel < 0)
    sel += nitems;
  if (sel != menu_sel) {
    menu_sel = sel;
    draw();
  }
}

static int is_wine(int pid) {
  char path[64], exe[512];
  snprintf(path, sizeof path, "/proc/%d/exe", pid);
  ssize_t n = readlink(path, exe, sizeof exe - 1);
  if (n <= 0)
    return 0;
  exe[n] = '\0';
  const char *base = strrchr(exe, '/');
  return !strncmp(base ? base + 1 : exe, "wine", 4);
}

static int fds_use_pad(int pid) {
  char dir[64], link[600], target[512];
  snprintf(dir, sizeof dir, "/proc/%d/fd", pid);
  DIR *d = opendir(dir);
  if (!d)
    return 0;
  struct dirent *e;
  int found = 0;
  while (!found && (e = readdir(d))) {
    if (e->d_name[0] == '.')
      continue;
    snprintf(link, sizeof link, "%s/%s", dir, e->d_name);
    ssize_t n = readlink(link, target, sizeof target - 1);
    if (n <= 0)
      continue;
    target[n] = '\0';
    if (!strncmp(target, "/dev/input/js", 13) ||
        !strncmp(target, "/dev/hidraw", 11))
      found = 1;
    for (int i = 0; !found && i < npads; i++)
      if (pads[i].path[0] && !strcmp(target, pads[i].path))
        found = 1;
  }
  closedir(d);
  return found;
}

static int maps_sdl(int pid) {
  char path[64];
  snprintf(path, sizeof path, "/proc/%d/maps", pid);
  FILE *f = fopen(path, "r");
  if (!f)
    return 0;
  char line[1024];
  int found = 0;
  while (!found && fgets(line, sizeof line, f))
    found = strstr(line, "/libSDL3.so") || strstr(line, "/libSDL2-2.0.so") ||
            strstr(line, "/libSDL-1.2.so");
  fclose(f);
  return found;
}

static int owns_pad(int pid) {
  return is_wine(pid) || maps_sdl(pid) || fds_use_pad(pid);
}

static int app_owns_pad(void) {
  if (!focus_pid)
    return 0;
  if (focus_game)
    return 1;
  uint64_t t = now_ms();
  if (pad_use_checked && t - pad_use_checked < 2000)
    return pad_use_cached;
  enum { MAXP = 8192 };
  static int pids[MAXP], ppids[MAXP];
  static char mark[MAXP];
  int n = 0;
  DIR *d = opendir("/proc");
  struct dirent *e;
  while (d && n < MAXP && (e = readdir(d))) {
    if (!isdigit((unsigned char)e->d_name[0]))
      continue;
    char path[64], buf[512];
    snprintf(path, sizeof path, "/proc/%s/stat", e->d_name);
    FILE *f = fopen(path, "r");
    if (!f)
      continue;
    size_t len = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[len] = '\0';
    char *close = strrchr(buf, ')');
    int ppid;
    if (!close || sscanf(close + 2, "%*c %d", &ppid) != 1)
      continue;
    pids[n] = atoi(e->d_name);
    ppids[n] = ppid;
    mark[n] = pids[n] == focus_pid;
    n++;
  }
  if (d)
    closedir(d);
  for (int changed = 1; changed;) {
    changed = 0;
    for (int i = 0; i < n; i++)
      if (!mark[i])
        for (int j = 0; j < n; j++)
          if (mark[j] && ppids[i] == pids[j]) {
            mark[i] = changed = 1;
            break;
          }
  }
  pad_use_cached = 0;
  for (int i = 0; i < n && !pad_use_cached; i++)
    if (mark[i])
      pad_use_cached = owns_pad(pids[i]);
  pad_use_checked = t;
  return pad_use_cached;
}

static int env_padkeys(int pid) {
  char path[64];
  snprintf(path, sizeof path, "/proc/%d/environ", pid);
  FILE *f = fopen(path, "r");
  if (!f)
    return 0;
  static char buf[65536];
  size_t n = fread(buf, 1, sizeof buf - 1, f);
  fclose(f);
  buf[n] = '\0';
  for (size_t i = 0; i < n; i += strlen(buf + i) + 1)
    if (!strcmp(buf + i, "TINYHAT_PAD=keys"))
      return 1;
  return 0;
}

static int key_named(const char *n, size_t len) {
  static const struct {
    const char *name;
    int code;
  } names[] = {
      {"ctrl", KEY_LEFTCTRL},   {"alt", KEY_LEFTALT},
      {"shift", KEY_LEFTSHIFT}, {"enter", KEY_ENTER},
      {"esc", KEY_ESC},         {"space", KEY_SPACE},
      {"tab", KEY_TAB},         {"backspace", KEY_BACKSPACE},
      {"up", KEY_UP},           {"down", KEY_DOWN},
      {"left", KEY_LEFT},       {"right", KEY_RIGHT},
      {"f1", KEY_F1},           {"f2", KEY_F2},
      {"f3", KEY_F3},           {"f4", KEY_F4},
      {"f5", KEY_F5},           {"f6", KEY_F6},
      {"f7", KEY_F7},           {"f8", KEY_F8},
      {"f9", KEY_F9},           {"f10", KEY_F10},
      {"f11", KEY_F11},         {"f12", KEY_F12},
  };
  static const int letters[26] = {
      KEY_A, KEY_B, KEY_C, KEY_D, KEY_E, KEY_F, KEY_G, KEY_H, KEY_I,
      KEY_J, KEY_K, KEY_L, KEY_M, KEY_N, KEY_O, KEY_P, KEY_Q, KEY_R,
      KEY_S, KEY_T, KEY_U, KEY_V, KEY_W, KEY_X, KEY_Y, KEY_Z};
  static const int digits[10] = {KEY_0, KEY_1, KEY_2, KEY_3, KEY_4,
                                 KEY_5, KEY_6, KEY_7, KEY_8, KEY_9};
  for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
    if (strlen(names[i].name) == len && !strncasecmp(n, names[i].name, len))
      return names[i].code;
  if (len == 1 && ((*n | 32) >= 'a' && (*n | 32) <= 'z'))
    return letters[(*n | 32) - 'a'];
  if (len == 1 && *n >= '0' && *n <= '9')
    return digits[*n - '0'];
  return 0;
}

static int button_named(const char *n, size_t len) {
  static const struct {
    const char *name;
    int b;
  } names[] = {
      {"south", SDL_GAMEPAD_BUTTON_SOUTH},
      {"east", SDL_GAMEPAD_BUTTON_EAST},
      {"west", SDL_GAMEPAD_BUTTON_WEST},
      {"north", SDL_GAMEPAD_BUTTON_NORTH},
      {"start", SDL_GAMEPAD_BUTTON_START},
      {"back", SDL_GAMEPAD_BUTTON_BACK},
      {"l", SDL_GAMEPAD_BUTTON_LEFT_SHOULDER},
      {"r", SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER},
      {"lstick", SDL_GAMEPAD_BUTTON_LEFT_STICK},
      {"rstick", SDL_GAMEPAD_BUTTON_RIGHT_STICK},
  };
  for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
    if (strlen(names[i].name) == len && !strncasecmp(n, names[i].name, len))
      return names[i].b;
  return -1;
}

static void env_extra_keys(int pid) {
  char path[64];
  memset(extra_key, 0, sizeof extra_key);
  if (pid <= 0)
    return;
  snprintf(path, sizeof path, "/proc/%d/environ", pid);
  FILE *f = fopen(path, "r");
  if (!f)
    return;
  static char buf[65536];
  size_t n = fread(buf, 1, sizeof buf - 1, f);
  fclose(f);
  buf[n] = '\0';
  for (size_t i = 0; i < n; i += strlen(buf + i) + 1) {
    if (strncmp(buf + i, "TINYHAT_PAD_KEYS=", 17))
      continue;
    for (const char *s = buf + i + 17; *s;) {
      size_t len = strcspn(s, " ,;");
      const char *eq = memchr(s, '=', len);
      if (eq) {
        int b = button_named(s, (size_t)(eq - s));
        int code = key_named(eq + 1, len - (size_t)(eq + 1 - s));
        if (b >= 0 && code)
          extra_key[b] = code;
      }
      s += len;
      s += strspn(s, " ,;");
    }
  }
}

static void padkeys_release(void) {
  for (int i = 0; i < SDL_GAMEPAD_BUTTON_COUNT; i++)
    if (padkey_sent[i]) {
      send_key(padkey_sent[i], 0);
      padkey_sent[i] = 0;
    }
  if (stick_key)
    send_key(stick_key, 0);
  stick_key = 0;
}

static int padkeys_active(void) { return mode == IDLE && focus_padkeys; }

static int pointer_allowed(void) {
  return mode == IDLE && !focus_padkeys && !app_owns_pad();
}

static void read_focus(void) {
  int pid = 0, game = 0;
  FILE *f = fopen(focus_path, "r");
  if (f) {
    if (fscanf(f, "%d %d", &pid, &game) != 2)
      pid = game = 0;
    fclose(f);
  }
  if (pid != focus_pid) {
    pad_use_checked = 0;
    padkeys_release();
    focus_padkeys = pid > 0 && env_padkeys(pid);
    env_extra_keys(pid);
  }
  focus_pid = pid;
  focus_game = game;
  if (focus_game && mode != IDLE && !game_keys)
    close_overlay();
}

static int motion_wanted(void) {
  if (close_pid)
    return 1;
  if (padkeys_active())
    return 0;
  if (chord_role >= 0)
    return 1;
  int sticks =
      fabsf(lx) > DEADZONE || fabsf(ly) > DEADZONE || fabsf(ry) > DEADZONE;
  int held = dpad[0] || dpad[1] || dpad[2] || dpad[3];
  if (mode == KEYS)
    return held || fabsf(lx) > 0.5f || fabsf(ly) > 0.5f;
  if (mode == MENU)
    return 0;
  return held || sticks;
}

static int need_polling(void) {
  for (int i = 0; i < npads; i++)
    if (pads[i].fd < 0)
      return 1;
  return 0;
}

static void rearm(void) {
  int ms = motion_wanted()     ? TICK_MS
           : hotplug_pumps > 0 ? 500
           : need_polling()    ? 33
                               : 0;
  struct itimerspec it = {0};
  if (ms) {
    it.it_value.tv_nsec = it.it_interval.tv_nsec = (long)ms * 1000000;
  }
  timerfd_settime(timer_fd, 0, &it, NULL);
}

static int held_dir(void) {
  if (dpad[0] || ly < -0.5f)
    return 0;
  if (dpad[1] || ly > 0.5f)
    return 1;
  if (dpad[2] || lx < -0.5f)
    return 2;
  if (dpad[3] || lx > 0.5f)
    return 3;
  return -1;
}

static float shape(float v) {
  float a = fabsf(v);
  if (a < DEADZONE)
    return 0;
  a = (a - (float)DEADZONE) / (1.0f - (float)DEADZONE);
  return copysignf(a * a, v);
}

static void chord_flush(void) {
  if (chord_role < 0)
    return;
  if (chord_role == RB)
    pointer_button(BTN_LEFT, left_down = 1);
  else
    pointer_button(BTN_RIGHT, right_down = 1);
  chord_role = -1;
}

static void scroll_steps(int steps) {
  zwlr_virtual_pointer_v1_axis_source(vpointer, WL_POINTER_AXIS_SOURCE_WHEEL);
  zwlr_virtual_pointer_v1_axis_discrete(
      vpointer, (uint32_t)now_ms(), WL_POINTER_AXIS_VERTICAL_SCROLL,
      wl_fixed_from_int(15 * steps), steps);
  zwlr_virtual_pointer_v1_frame(vpointer);
}

static void shoulder(int i, int down);

static int shoulder_key(int i) {
  return mode == IDLE &&
         extra_key[i ? SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER
                     : SDL_GAMEPAD_BUTTON_LEFT_SHOULDER];
}

static void tick(void) {
  if (chord_role >= 0 && now_ms() >= chord_at)
    chord_flush();
  if (close_pid && now_ms() >= close_at) {
    if (close_pid == focus_pid && kill(close_pid, 0) == 0)
      kill(close_pid, SIGTERM);
    close_pid = 0;
  }
  if (mode == KEYS) {
    int dir = held_dir();
    uint64_t t = now_ms();
    if (dir < 0) {
      repeat_dir = -1;
    } else if (dir != repeat_dir) {
      repeat_dir = dir;
      repeat_at = t + 350;
      keys_move(dir);
    } else if (t >= repeat_at) {
      repeat_at = t + 90;
      keys_move(dir);
    }
    return;
  }
  if (!pointer_allowed() || !vpointer)
    return;
  double dx = (dpad[3] - dpad[2]) + shape(lx),
         dy = (dpad[1] - dpad[0]) + shape(ly);
  if (dx != 0 || dy != 0) {
    int boost = 0;
    for (int i = 0; i < 2; i++)
      if (shoulder_down[i])
        boost = shoulder_boost[i] = 1;
    speed_ramp = speed_ramp < 1 ? speed_ramp + TICK_MS / 700.0 : 1;
    double v = boost ? 3 + 19 * speed_ramp * speed_ramp
                     : 0.5 + 1.5 * speed_ramp;
    zwlr_virtual_pointer_v1_motion(vpointer, (uint32_t)now_ms(),
                                   wl_fixed_from_double(dx * v),
                                   wl_fixed_from_double(dy * v));
    zwlr_virtual_pointer_v1_frame(vpointer);
  } else {
    speed_ramp = 0;
  }
  uint64_t t = now_ms();
  for (int i = 0; i < 2; i++)
    if (shoulder_down[i] && !shoulder_boost[i] && !shoulder_key(i) &&
        t >= shoulder_at[i]) {
      shoulder_at[i] = t + 90;
      scroll_steps(i ? 1 : -1);
    }
  float s = shape(ry);
  if (s != 0) {
    scroll_acc += s * 0.35;
    int steps = (int)scroll_acc;
    if (steps) {
      scroll_acc -= steps;
      scroll_steps(steps);
    }
  } else {
    scroll_acc = 0;
  }
}

static void shoulder(int i, int down) {
  if (down && !shoulder_down[i]) {
    shoulder_boost[i] = 0;
    shoulder_at[i] = now_ms() + 350;
  } else if (!down && shoulder_down[i] && !shoulder_boost[i] &&
             !shoulder_key(i) &&
             now_ms() < shoulder_at[i] && pointer_allowed() && vpointer) {
    scroll_steps(i ? 1 : -1);
  }
  shoulder_down[i] = down;
}

static pad *find_pad(SDL_JoystickID id) {
  for (int i = 0; i < npads; i++)
    if (pads[i].id == id)
      return &pads[i];
  return NULL;
}

static void pad_added(SDL_JoystickID id) {
  if (npads >= MAXPADS || find_pad(id))
    return;
  SDL_Gamepad *gp = SDL_OpenGamepad(id);
  if (!gp)
    return;
  pad *p = &pads[npads++];
  memset(p, 0, sizeof *p);
  p->gp = gp;
  p->id = id;
  p->fd = -1;
  const char *path = SDL_GetGamepadPath(gp);
  if (path) {
    snprintf(p->path, sizeof p->path, "%s", path);
    p->fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
  }
  for (int r = 0; r < NROLES; r++)
    p->role[r] = SDL_GAMEPAD_BUTTON_INVALID;
  static const SDL_GamepadButton face[] = {
      SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_EAST,
      SDL_GAMEPAD_BUTTON_WEST, SDL_GAMEPAD_BUTTON_NORTH};
  for (size_t i = 0; i < SDL_arraysize(face); i++) {
    switch (SDL_GetGamepadButtonLabel(gp, face[i])) {
    case SDL_GAMEPAD_BUTTON_LABEL_A:
      p->role[RA] = face[i];
      break;
    case SDL_GAMEPAD_BUTTON_LABEL_B:
      p->role[RB] = face[i];
      break;
    case SDL_GAMEPAD_BUTTON_LABEL_X:
      p->role[RX] = face[i];
      break;
    case SDL_GAMEPAD_BUTTON_LABEL_Y:
      p->role[RY] = face[i];
      break;
    default:
      break;
    }
  }
  if (p->role[RA] == SDL_GAMEPAD_BUTTON_INVALID ||
      p->role[RB] == SDL_GAMEPAD_BUTTON_INVALID ||
      p->role[RX] == SDL_GAMEPAD_BUTTON_INVALID ||
      p->role[RY] == SDL_GAMEPAD_BUTTON_INVALID) {
    p->role[RB] = SDL_GAMEPAD_BUTTON_SOUTH;
    p->role[RA] = SDL_GAMEPAD_BUTTON_EAST;
    p->role[RY] = SDL_GAMEPAD_BUTTON_WEST;
    p->role[RX] = SDL_GAMEPAD_BUTTON_NORTH;
  }
}

static void pad_removed(SDL_JoystickID id) {
  pad *p = find_pad(id);
  if (!p)
    return;
  if (p->fd >= 0)
    close(p->fd);
  SDL_CloseGamepad(p->gp);
  *p = pads[--npads];
  if (!npads && !nkeypads) {
    memset(dpad, 0, sizeof dpad);
    lx = ly = rx = ry = 0;
    start_down = back_down = combo = 0;
    shoulder_down[0] = shoulder_down[1] = 0;
    if (left_down)
      pointer_button(BTN_LEFT, left_down = 0);
    if (right_down)
      pointer_button(BTN_RIGHT, right_down = 0);
    if (mode != IDLE)
      close_overlay();
    wl_display_flush(dpy);
    SDL_Quit();
    exit(0);
  }
}

static int role_of(pad *p, SDL_GamepadButton b) {
  for (int r = 0; r < NROLES; r++)
    if (p->role[r] == b)
      return r;
  return -1;
}

static void button(pad *p, SDL_GamepadButton b, int down);

static int keypad_bit(const unsigned long *bits, int code) {
  return (int)(bits[code / (8 * sizeof(long))] >> (code % (8 * sizeof(long))) &
               1);
}

static int keypad_count(const unsigned long *bits) {
  int n = 0;
  for (int c = 1; c <= KEY_MAX; c++)
    n += keypad_bit(bits, c);
  return n;
}

static void keypad_scan(void) {
  DIR *d = opendir("/dev/input");
  struct dirent *e;
  while (d && nkeypads < MAXPADS && (e = readdir(d))) {
    char path[64];
    if (strncmp(e->d_name, "event", 5))
      continue;
    snprintf(path, sizeof path, "/dev/input/%s", e->d_name);
    int known = 0;
    for (int i = 0; i < nkeypads && !known; i++)
      known = !strcmp(keypads[i].path, path);
    for (int i = 0; i < npads && !known; i++)
      known = !strcmp(pads[i].path, path);
    if (known)
      continue;
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
      continue;
    unsigned long bits[KEY_MAX / (8 * sizeof(long)) + 1] = {0};
    if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof bits), bits) < 0 ||
        !keypad_bit(bits, KEY_UP) || !keypad_bit(bits, KEY_DOWN) ||
        !keypad_bit(bits, KEY_LEFT) || !keypad_bit(bits, KEY_RIGHT) ||
        (keypad_bit(bits, KEY_A) && keypad_bit(bits, KEY_Z)) ||
        keypad_count(bits) > 64) {
      close(fd);
      continue;
    }
    memset(&keypads[nkeypads], 0, sizeof keypads[0]);
    keypads[nkeypads].fd = fd;
    snprintf(keypads[nkeypads].path, sizeof keypads[0].path, "%s", path);
    pad *p = &keypads[nkeypads].p;
    p->fd = -1;
    p->role[RB] = SDL_GAMEPAD_BUTTON_SOUTH;
    p->role[RA] = SDL_GAMEPAD_BUTTON_EAST;
    p->role[RY] = SDL_GAMEPAD_BUTTON_WEST;
    p->role[RX] = SDL_GAMEPAD_BUTTON_NORTH;
    nkeypads++;
  }
  if (d)
    closedir(d);
}

static void keypad_grab(void) {
  int want = mode != IDLE || pointer_allowed();
  for (int i = 0; i < nkeypads; i++)
    if (keypads[i].grabbed != want &&
        ioctl(keypads[i].fd, EVIOCGRAB, (void *)(intptr_t)want) == 0)
      keypads[i].grabbed = want;
}

static SDL_GamepadButton keypad_button(int code) {
  switch (code) {
  case KEY_UP:
  case BTN_DPAD_UP:
    return SDL_GAMEPAD_BUTTON_DPAD_UP;
  case KEY_DOWN:
  case BTN_DPAD_DOWN:
    return SDL_GAMEPAD_BUTTON_DPAD_DOWN;
  case KEY_LEFT:
  case BTN_DPAD_LEFT:
    return SDL_GAMEPAD_BUTTON_DPAD_LEFT;
  case KEY_RIGHT:
  case BTN_DPAD_RIGHT:
    return SDL_GAMEPAD_BUTTON_DPAD_RIGHT;
  case KEY_ENTER:
  case KEY_KPENTER:
  case KEY_SPACE:
  case BTN_SOUTH:
    return SDL_GAMEPAD_BUTTON_SOUTH;
  case KEY_ESC:
  case KEY_BACKSPACE:
  case BTN_EAST:
    return SDL_GAMEPAD_BUTTON_EAST;
  case KEY_MENU:
  case KEY_COMPOSE:
  case BTN_WEST:
    return SDL_GAMEPAD_BUTTON_WEST;
  case KEY_TAB:
  case BTN_NORTH:
    return SDL_GAMEPAD_BUTTON_NORTH;
  case KEY_PAGEUP:
  case BTN_TL:
    return SDL_GAMEPAD_BUTTON_LEFT_SHOULDER;
  case KEY_PAGEDOWN:
  case BTN_TR:
    return SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER;
  case KEY_LEFTSHIFT:
  case KEY_RIGHTSHIFT:
  case KEY_SELECT:
  case BTN_SELECT:
    return SDL_GAMEPAD_BUTTON_BACK;
  case KEY_HOME:
  case KEY_HOMEPAGE:
  case BTN_START:
    return SDL_GAMEPAD_BUTTON_START;
  default:
    return SDL_GAMEPAD_BUTTON_INVALID;
  }
}

static void keypad_read(int i) {
  struct input_event ev[32];
  ssize_t n;
  while ((n = read(keypads[i].fd, ev, sizeof ev)) > 0)
    for (size_t j = 0; j < (size_t)n / sizeof ev[0]; j++) {
      if (ev[j].type != EV_KEY || ev[j].value == 2)
        continue;
      SDL_GamepadButton b = keypad_button(ev[j].code);
      if (b != SDL_GAMEPAD_BUTTON_INVALID)
        button(&keypads[i].p, b, ev[j].value != 0);
    }
  if (n < 0 && errno != EAGAIN) {
    close(keypads[i].fd);
    keypads[i] = keypads[--nkeypads];
  }
}

static void button(pad *p, SDL_GamepadButton b, int down) {
  switch (b) {
  case SDL_GAMEPAD_BUTTON_DPAD_UP:
    dpad[0] = down;
    break;
  case SDL_GAMEPAD_BUTTON_DPAD_DOWN:
    dpad[1] = down;
    break;
  case SDL_GAMEPAD_BUTTON_DPAD_LEFT:
    dpad[2] = down;
    break;
  case SDL_GAMEPAD_BUTTON_DPAD_RIGHT:
    dpad[3] = down;
    break;
  case SDL_GAMEPAD_BUTTON_START:
    start_down = down;
    break;
  case SDL_GAMEPAD_BUTTON_BACK:
    back_down = down;
    break;
  case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER:
    shoulder(0, down);
    break;
  case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER:
    shoulder(1, down);
    break;
  default:
    break;
  }
  if (down && start_down && back_down) {
    combo = 1;
    if (mode == KEYS)
      close_overlay();
    else
      open_keys(focus_game);
    return;
  }
  if (combo) {
    if (!start_down && !back_down)
      combo = 0;
    return;
  }
  int role = role_of(p, b);
  if (b >= 0 && b < SDL_GAMEPAD_BUTTON_COUNT && !down && padkey_sent[b]) {
    send_key(padkey_sent[b], 0);
    padkey_sent[b] = 0;
    return;
  }
  if (down && mode == IDLE && b >= 0 && b < SDL_GAMEPAD_BUTTON_COUNT &&
      extra_key[b]) {
    send_key(extra_key[b], 1);
    padkey_sent[b] = extra_key[b];
    return;
  }
  if (!p->gp && padkeys_active())
    return;
  if (down && padkeys_active()) {
    int code = b == SDL_GAMEPAD_BUTTON_DPAD_UP      ? KEY_UP
               : b == SDL_GAMEPAD_BUTTON_DPAD_DOWN  ? KEY_DOWN
               : b == SDL_GAMEPAD_BUTTON_DPAD_LEFT  ? KEY_LEFT
               : b == SDL_GAMEPAD_BUTTON_DPAD_RIGHT ? KEY_RIGHT
               : role == RB                         ? KEY_ENTER
               : role == RA                         ? KEY_ESC
               : role == RY                         ? KEY_SPACE
               : role == RX                         ? KEY_F10
                                                    : 0;
    if (code) {
      send_key(code, 1);
      padkey_sent[b] = code;
    }
    return;
  }
  if (!down) {
    if ((role == RB || role == RA) && chord_role == role)
      chord_flush();
    if ((role == RB || role == RA) && middle_down)
      pointer_button(BTN_MIDDLE, middle_down = 0);
    else if ((role == RB || role == RA) && chord_used)
      chord_used = 0;
    if (role == RB && left_down)
      pointer_button(BTN_LEFT, left_down = 0);
    if (role == RA && right_down)
      pointer_button(BTN_RIGHT, right_down = 0);
    return;
  }
  if (mode == MENU) {
    if (b >= SDL_GAMEPAD_BUTTON_DPAD_UP && b <= SDL_GAMEPAD_BUTTON_DPAD_RIGHT)
      menu_aim((float)(dpad[3] - dpad[2]), (float)(dpad[1] - dpad[0]));
    else if ((role == RB || b == SDL_GAMEPAD_BUTTON_START) && menu_sel >= 0) {
      item it = items[menu_sel];
      close_overlay();
      if (it.act) {
        wl_display_roundtrip(dpy);
        window_action(it.act);
        wl_display_flush(dpy);
      } else
        launch(it.exec);
    } else if ((role == RA || role == RY) && window_menu) {
      load_items();
      menu_sel = -1;
      draw();
    } else if (role == RY)
      open_window_menu();
    else if (role == RA)
      close_overlay();
    else if (role == RX && !window_menu)
      open_keys(0);
    return;
  }
  if (mode == KEYS) {
    if (role == RB)
      press_selected_key();
    else if (role == RA)
      tap_key(KEY_BACKSPACE, 0);
    else if (role == RY)
      tap_key(KEY_SPACE, 0);
    else if (role == RX)
      close_overlay();
    else if (b == SDL_GAMEPAD_BUTTON_START)
      tap_key(KEY_ENTER, 0);
    else if (b == SDL_GAMEPAD_BUTTON_BACK) {
      shift_latched = !shift_latched;
      draw();
    }
    return;
  }
  if ((role == RB || role == RA) && pointer_allowed()) {
    if (chord_role >= 0 && chord_role != role) {
      chord_role = -1;
      chord_used = 1;
      pointer_button(BTN_MIDDLE, middle_down = 1);
    } else if (!middle_down) {
      chord_flush();
      chord_role = role;
      chord_at = now_ms() + 60;
    }
    return;
  }
  if (app_owns_pad())
    return;
  if (role == RY) {
    load_items();
    menu_sel = -1;
    open_overlay(MENU);
  } else if (role == RX) {
    open_keys(0);
  }
}

static void axis(SDL_GamepadAxis a, Sint16 value) {
  float v = value / 32767.0f;
  switch (a) {
  case SDL_GAMEPAD_AXIS_LEFTX:
    lx = v;
    break;
  case SDL_GAMEPAD_AXIS_LEFTY:
    ly = v;
    break;
  case SDL_GAMEPAD_AXIS_RIGHTX:
    rx = v;
    break;
  case SDL_GAMEPAD_AXIS_RIGHTY:
    ry = v;
    break;
  default:
    return;
  }
  if (mode == MENU &&
      (a == SDL_GAMEPAD_AXIS_LEFTX || a == SDL_GAMEPAD_AXIS_LEFTY))
    menu_aim(lx, ly);
  if (a == SDL_GAMEPAD_AXIS_LEFTX || a == SDL_GAMEPAD_AXIS_LEFTY) {
    int code = !padkeys_active() ? 0
               : ly < -0.5f      ? KEY_UP
               : ly > 0.5f       ? KEY_DOWN
               : lx < -0.5f      ? KEY_LEFT
               : lx > 0.5f       ? KEY_RIGHT
                                 : 0;
    if (code != stick_key) {
      if (stick_key)
        send_key(stick_key, 0);
      if (code)
        send_key(code, 1);
      stick_key = code;
    }
  }
}

static void pump(void) {
  SDL_Event e;
  SDL_PumpEvents();
  while (SDL_PollEvent(&e)) {
    switch (e.type) {
    case SDL_EVENT_GAMEPAD_ADDED:
      pad_added(e.gdevice.which);
      break;
    case SDL_EVENT_GAMEPAD_REMOVED:
      pad_removed(e.gdevice.which);
      break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP: {
      pad *p = find_pad(e.gbutton.which);
      if (p)
        button(p, (SDL_GamepadButton)e.gbutton.button, e.gbutton.down);
      break;
    }
    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
      axis((SDL_GamepadAxis)e.gaxis.axis, e.gaxis.value);
      break;
    default:
      break;
    }
  }
}

static void registry_global(void *data, struct wl_registry *reg, uint32_t name,
                            const char *iface, uint32_t version) {
  (void)data;
  if (!strcmp(iface, wl_compositor_interface.name)) {
    compositor_version = version < 6 ? version : 6;
    compositor = wl_registry_bind(reg, name, &wl_compositor_interface,
                                  compositor_version);
  } else if (!strcmp(iface, wl_shm_interface.name)) {
    shm = wl_registry_bind(reg, name, &wl_shm_interface, 1);
  } else if (!strcmp(iface, wl_seat_interface.name) && !seat) {
    seat = wl_registry_bind(reg, name, &wl_seat_interface, 1);
  } else if (!strcmp(iface, zwlr_layer_shell_v1_interface.name)) {
    layer_shell = wl_registry_bind(reg, name, &zwlr_layer_shell_v1_interface,
                                   version < 4 ? version : 4);
  } else if (!strcmp(iface, zwlr_virtual_pointer_manager_v1_interface.name)) {
    pointer_mgr = wl_registry_bind(
        reg, name, &zwlr_virtual_pointer_manager_v1_interface, 1);
  } else if (!strcmp(iface, zwp_virtual_keyboard_manager_v1_interface.name)) {
    keyboard_mgr = wl_registry_bind(
        reg, name, &zwp_virtual_keyboard_manager_v1_interface, 1);
  }
}

static void registry_remove(void *data, struct wl_registry *reg,
                            uint32_t name) {
  (void)data;
  (void)reg;
  (void)name;
}

static const struct wl_registry_listener registry_listener = {
    .global = registry_global, .global_remove = registry_remove};

static void setup_keyboard(void) {
  if (!keyboard_mgr || !seat || !keymap)
    return;
  char *text = xkb_keymap_get_as_string(keymap, XKB_KEYMAP_FORMAT_TEXT_V1);
  if (!text)
    return;
  size_t size = strlen(text) + 1;
  int fd = memfd_create("tinyhat-onscreen-keymap", MFD_CLOEXEC);
  if (fd >= 0 && write(fd, text, size) == (ssize_t)size) {
    vkeyboard = zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(
        keyboard_mgr, seat);
    zwp_virtual_keyboard_v1_keymap(vkeyboard, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1,
                                   fd, (uint32_t)size);
    kstate = xkb_state_new(keymap);
  }
  if (fd >= 0)
    close(fd);
  free(text);
}

static void watch_inotify(void) {
  char buf[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
  ssize_t n;
  while ((n = read(notify_fd, buf, sizeof buf)) > 0) {
    for (char *p = buf; p < buf + n;) {
      struct inotify_event *e = (struct inotify_event *)p;
      if (e->wd == runtime_wd) {
        if (e->len && !strcmp(e->name, "tinyhat-focus"))
          read_focus();
      } else {
        hotplug_pumps = 4;
      }
      p += sizeof *e + e->len;
    }
  }
}

static int lock_instance(void) {
  const char *rt = getenv("XDG_RUNTIME_DIR");
  char path[512];
  snprintf(path, sizeof path, "%s/tinyhat-onscreen.lock", rt);
  int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
  return fd >= 0 && !flock(fd, LOCK_EX | LOCK_NB);
}

int main(int argc, char *argv[]) {
  if (argc > 1) {
    fprintf(stderr, "usage: %s\n", argv[0]);
    return 2;
  }
  const char *rt = getenv("XDG_RUNTIME_DIR");
  if (!rt || !*rt) {
    fprintf(stderr, "tinyhat-onscreen: XDG_RUNTIME_DIR is not set\n");
    return 1;
  }
  if (!lock_instance())
    return 0;
  signal(SIGCHLD, SIG_IGN);
  signal(SIGPIPE, SIG_IGN);
  if (!(dpy = wl_display_connect(NULL))) {
    fprintf(stderr,
            "tinyhat-onscreen: could not connect to the Wayland display\n");
    return 1;
  }
  struct wl_registry *reg = wl_display_get_registry(dpy);
  wl_registry_add_listener(reg, &registry_listener, NULL);
  wl_display_roundtrip(dpy);
  if (!layer_shell || !pointer_mgr || !keyboard_mgr || !seat || !shm ||
      !compositor) {
    fprintf(stderr, "tinyhat-onscreen: the compositor lacks layer shell, "
                    "virtual pointer or virtual keyboard support\n");
    return 1;
  }
  xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
  keymap_load();
  vpointer =
      zwlr_virtual_pointer_manager_v1_create_virtual_pointer(pointer_mgr, seat);
  setup_keyboard();
  snprintf(focus_path, sizeof focus_path, "%s/tinyhat-focus", rt);
  read_focus();
  SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
  SDL_SetHint(SDL_HINT_APP_NAME, "Tiny Hat on-screen controls");
  if (!SDL_Init(SDL_INIT_GAMEPAD)) {
    fprintf(stderr, "tinyhat-onscreen: %s\n", SDL_GetError());
    return 1;
  }
  timer_fd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
  notify_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
  inotify_add_watch(notify_fd, "/dev/input", IN_CREATE | IN_DELETE | IN_ATTRIB);
  runtime_wd = inotify_add_watch(notify_fd, rt, IN_MOVED_TO | IN_CLOSE_WRITE);
  hotplug_pumps = 10;
  pump();
  keypad_scan();
  rearm();
  for (;;) {
    struct pollfd fds[3 + 2 * MAXPADS];
    int nfds = 0;
    fds[nfds++] =
        (struct pollfd){.fd = wl_display_get_fd(dpy), .events = POLLIN};
    fds[nfds++] = (struct pollfd){.fd = timer_fd, .events = POLLIN};
    fds[nfds++] = (struct pollfd){.fd = notify_fd, .events = POLLIN};
    for (int i = 0; i < npads; i++)
      if (pads[i].fd >= 0)
        fds[nfds++] = (struct pollfd){.fd = pads[i].fd, .events = POLLIN};
    int keyfds = nfds;
    for (int i = 0; i < nkeypads; i++)
      fds[nfds++] = (struct pollfd){.fd = keypads[i].fd, .events = POLLIN};
    while (wl_display_prepare_read(dpy) != 0)
      wl_display_dispatch_pending(dpy);
    if (wl_display_flush(dpy) < 0 && errno != EAGAIN) {
      wl_display_cancel_read(dpy);
      break;
    }
    if (poll(fds, (nfds_t)nfds, -1) < 0) {
      wl_display_cancel_read(dpy);
      if (errno == EINTR)
        continue;
      break;
    }
    if (fds[0].revents & (POLLERR | POLLHUP)) {
      wl_display_cancel_read(dpy);
      break;
    }
    if (fds[0].revents & POLLIN) {
      if (wl_display_read_events(dpy) < 0)
        break;
    } else {
      wl_display_cancel_read(dpy);
    }
    if (wl_display_dispatch_pending(dpy) < 0)
      break;
    int activity = 0;
    if (fds[1].revents & POLLIN) {
      uint64_t expirations;
      if (read(timer_fd, &expirations, sizeof expirations) < 0 &&
          errno != EAGAIN)
        break;
      if (hotplug_pumps > 0)
        hotplug_pumps--;
      activity = 1;
      if (!npads && !nkeypads && !hotplug_pumps) {
        pump();
        keypad_scan();
        if (!npads && !nkeypads)
          break;
      }
    }
    if (fds[2].revents & POLLIN) {
      watch_inotify();
      activity = 1;
    }
    for (int i = nfds - 1; i >= keyfds; i--)
      if (fds[i].revents & (POLLIN | POLLERR | POLLHUP)) {
        keypad_read(i - keyfds);
        activity = 1;
      }
    for (int i = 3; i < keyfds; i++)
      if (fds[i].revents & (POLLIN | POLLERR | POLLHUP)) {
        char drain[1024];
        while (read(fds[i].fd, drain, sizeof drain) > 0)
          ;
        activity = 1;
      }
    if (activity) {
      pump();
      if (hotplug_pumps > 0)
        keypad_scan();
      if (fds[1].revents & POLLIN)
        tick();
      else if (mode == KEYS && held_dir() != repeat_dir)
        tick();
    }
    keypad_grab();
    rearm();
  }
  SDL_Quit();
  return 0;
}
