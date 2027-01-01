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
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <sys/un.h>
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
  LATCH_CBM = -8,
  ACT_MENU = -9,
  LATCH_ALT = -10,
  LATCH_SUPER = -11,
  ACT_BUTTONS = -12,
  ACT_SAVE = -13,
  ACT_LOAD = -14,
  ACT_KEYBOARD = -15,
  ACT_SAVEQUIT = -16,
  ACT_SLOWER = -17,
  ACT_FASTER = -18,
  ACT_SYMBOLS = -19,
  ACT_HIDE = -20,
  ACT_DONE = -21,
  PICK_LAYOUT = -100,
  PICK_SETUP = -200
};

#define SYM(c) (0x1000 + (c))
#define BOTH(a, b) ((a) | (b) << 16)

#define MAXPADS 8
#define MAXITEMS 8
static double zoom = 1;
#define MENU_SIZE ((int)(460 * zoom))
#define CAP_H ((int)(44 * zoom))
#define CAP_GAP ((int)ceil(6 * zoom))
#define PAD_EDGE ((int)(10 * zoom))
#define BAR_W (has_bar() ? (int)(24 * zoom) : 0)
#define THUMB_H ((int)(40 * zoom))
#define MIN_TEXT 10.0
#define DEADZONE 0.22
#define TICK_MS 16

typedef struct {
  SDL_Gamepad *gp;
  SDL_JoystickID id;
  int fd;
  char path[256];
  SDL_GamepadButton role[NROLES];
  int handheld, trigger[2], grabbed, sdl_fd;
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

static const keydef row_game[] = {
    {ACT_BACK, 3.4}, {ACT_BUTTONS, 2.6}, {ACT_MENU, 3.2}, {ACT_CLOSE, 3.2}};
static const keydef row_game_small[] = {
    {ACT_BACK, 1.5}, {ACT_BUTTONS, 1.4}, {ACT_CLOSE, 1.5}};
static const keydef row_num0[] = {
    {KEY_7, 1}, {KEY_8, 1}, {KEY_9, 1}, {KEY_BACKSPACE, 1.4}};
static const keydef row_num1[] = {
    {KEY_4, 1}, {KEY_5, 1}, {KEY_6, 1}, {KEY_MINUS, 1.4}};
static const keydef row_num2[] = {
    {KEY_1, 1}, {KEY_2, 1}, {KEY_3, 1}, {KEY_DOT, 1.4}};
static const keydef row_num3[] = {
    {ACT_LAYOUT, 1}, {KEY_0, 1}, {KEY_ENTER, 2.4}};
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
static const keydef row3_prog[] = {
    {KEY_LEFTSHIFT, 1.4}, {KEY_102ND, 1}, {KEY_Z, 1},   {KEY_X, 1},
    {KEY_C, 1},           {KEY_V, 1},     {KEY_B, 1},   {KEY_N, 1},
    {KEY_M, 1},           {KEY_COMMA, 1}, {KEY_DOT, 1}, {KEY_SLASH, 1},
    {LATCH_CTRL, 1.2},    {LATCH_ALT, 1}};
static const keydef row4_normal[] = {
    {LATCH_CTRL, 1.3}, {LATCH_SUPER, 1.3}, {LATCH_ALT, 1.3},
    {ACT_LAYOUT, 2.4}, {KEY_SPACE, 4.3},   {KEY_LEFT, 1},
    {KEY_UP, 1},       {KEY_DOWN, 1},      {KEY_RIGHT, 1}};
static const keydef row4[] = {{ACT_LAYOUT, 2.6}, {KEY_SPACE, 6},
                              {KEY_LEFT, 1},     {KEY_UP, 1},
                              {KEY_DOWN, 1},     {KEY_RIGHT, 1}};
static const keydef row4_prog[] = {
    {ACT_LAYOUT, 2.4}, {LATCH_SUPER, 1.3},    {ACT_CTRLSPACE, 2},
    {KEY_SPACE, 2.7},  {ACT_CTRLSPACE2, 2.2}, {KEY_LEFT, 1},
    {KEY_UP, 1},       {KEY_DOWN, 1},         {KEY_RIGHT, 1}};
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
static const rowdef rows_normal[] = {ROW(row_game), ROW(row0),
                                     ROW(row1),     ROW(row2),
                                     ROW(row3),     ROW(row4_normal)};
static const rowdef rows_numbers[] = {ROW(row_game_small), ROW(row_num0),
                                      ROW(row_num1), ROW(row_num2),
                                      ROW(row_num3)};
static const rowdef rows_prog[] = {ROW(row_game), ROW(row_sym), ROW(row0),
                                   ROW(row1),     ROW(row2),    ROW(row3_prog),
                                   ROW(row4_prog)};
static const rowdef rows_c64[] = {ROW(row_game), ROW(row_c64), ROW(row0),
                                  ROW(row1),     ROW(row2),    ROW(row3),
                                  ROW(row4)};
static const rowdef rows_zx[] = {ROW(row_game), ROW(row_zx0), ROW(row_zx1),
                                 ROW(row_zx2),  ROW(row_zx3), ROW(row_zx4)};

static const keydef row_pick[][1] = {{{PICK_LAYOUT, 4.4}},
                                     {{PICK_LAYOUT + 1, 4.4}},
                                     {{PICK_LAYOUT + 2, 4.4}},
                                     {{PICK_LAYOUT + 3, 4.4}},
                                     {{PICK_LAYOUT + 4, 4.4}}};
static const rowdef rows_pick[] = {ROW(row_game_small), ROW(row_pick[0]),
                                   ROW(row_pick[1]),    ROW(row_pick[2]),
                                   ROW(row_pick[3]),    ROW(row_pick[4])};

static const struct {
  const char *name, *keys;
} setups[] = {
    {"Joystick", " joystick"},
    {"Arrows + Space", " keys b=space a=space x=enter y=esc start=enter"},
    {"Arrows + Ctrl/Alt", " keys b=ctrl a=alt x=space y=esc start=enter"},
    {"Arrows + Enter", " keys b=enter a=esc x=space y=ctrl start=enter"},
    {"Choose keys…", NULL},
};
static const keydef row_setup[][1] = {{{PICK_SETUP, 4.4}},
                                      {{PICK_SETUP + 1, 4.4}},
                                      {{PICK_SETUP + 2, 4.4}},
                                      {{PICK_SETUP + 3, 4.4}},
                                      {{PICK_SETUP + 4, 4.4}}};
static const rowdef rows_setup[] = {ROW(row_game_small), ROW(row_setup[0]),
                                    ROW(row_setup[1]),   ROW(row_setup[2]),
                                    ROW(row_setup[3]),   ROW(row_setup[4])};
_Static_assert(SDL_arraysize(setups) == SDL_arraysize(row_setup),
               "one row for each button setup");

static const keydef row_pause[][1] = {
    {{ACT_BACK, 4.4}},    {{ACT_SAVE, 4.4}},     {{ACT_LOAD, 4.4}},
    {{ACT_BUTTONS, 4.4}}, {{ACT_KEYBOARD, 4.4}}, {{ACT_SAVEQUIT, 4.4}},
    {{ACT_CLOSE, 4.4}}};
static const keydef row_speed[] = {{ACT_SLOWER, 2.2}, {ACT_FASTER, 2.2}};
static const rowdef rows_pause[] = {
    ROW(row_pause[0]), ROW(row_pause[1]), ROW(row_pause[2]), ROW(row_speed),
    ROW(row_pause[3]), ROW(row_pause[4]), ROW(row_pause[5]), ROW(row_pause[6])};

static const keydef row_pw0[] = {
    {SYM('1'), 1}, {SYM('2'), 1}, {SYM('3'), 1}, {SYM('4'), 1}, {SYM('5'), 1},
    {SYM('6'), 1}, {SYM('7'), 1}, {SYM('8'), 1}, {SYM('9'), 1}, {SYM('0'), 1}};
static const keydef row_pw1[] = {
    {SYM('q'), 1}, {SYM('w'), 1}, {SYM('e'), 1}, {SYM('r'), 1}, {SYM('t'), 1},
    {SYM('y'), 1}, {SYM('u'), 1}, {SYM('i'), 1}, {SYM('o'), 1}, {SYM('p'), 1}};
static const keydef row_pw2[] = {{SYM('a'), 1}, {SYM('s'), 1}, {SYM('d'), 1},
                                 {SYM('f'), 1}, {SYM('g'), 1}, {SYM('h'), 1},
                                 {SYM('j'), 1}, {SYM('k'), 1}, {SYM('l'), 1}};
static const keydef row_pw3[] = {
    {KEY_LEFTSHIFT, 1.5}, {SYM('z'), 1}, {SYM('x'), 1},
    {SYM('c'), 1},        {SYM('v'), 1}, {SYM('b'), 1},
    {SYM('n'), 1},        {SYM('m'), 1}, {KEY_BACKSPACE, 1.5}};
static const keydef row_pw4[] = {
    {ACT_SYMBOLS, 2}, {KEY_SPACE, 4}, {ACT_HIDE, 2}, {ACT_DONE, 2}};
static const keydef row_ps0[] = {
    {SYM('!'), 1}, {SYM('"'), 1},  {SYM('#'), 1}, {SYM('$'), 1}, {SYM('%'), 1},
    {SYM('&'), 1}, {SYM('\''), 1}, {SYM('('), 1}, {SYM(')'), 1}, {SYM('*'), 1}};
static const keydef row_ps1[] = {
    {SYM('+'), 1}, {SYM(','), 1}, {SYM('-'), 1}, {SYM('.'), 1}, {SYM('/'), 1},
    {SYM(':'), 1}, {SYM(';'), 1}, {SYM('<'), 1}, {SYM('='), 1}, {SYM('>'), 1}};
static const keydef row_ps2[] = {
    {SYM('?'), 1}, {SYM('@'), 1}, {SYM('['), 1}, {SYM('\\'), 1}, {SYM(']'), 1},
    {SYM('^'), 1}, {SYM('_'), 1}, {SYM('`'), 1}, {SYM('{'), 1},  {SYM('|'), 1}};
static const keydef row_ps3[] = {
    {SYM('}'), 1}, {SYM('~'), 1}, {KEY_BACKSPACE, 1.5}};
static const rowdef rows_password[] = {ROW(row_game), ROW(row_pw0),
                                       ROW(row_pw1),  ROW(row_pw2),
                                       ROW(row_pw3),  ROW(row_pw4)};
static const rowdef rows_symbols[] = {ROW(row_game), ROW(row_ps0),
                                      ROW(row_ps1),  ROW(row_ps2),
                                      ROW(row_ps3),  ROW(row_pw4)};

static const struct {
  const char *id, *name;
  const rowdef *rows;
  int n;
  double cols;
} layouts[] = {
    {"normal", "Normal", rows_normal, SDL_arraysize(rows_normal), 15.6},
    {"numbers", "Numbers", rows_numbers, SDL_arraysize(rows_numbers), 4.4},
    {"programming", "Programming", rows_prog, SDL_arraysize(rows_prog), 15.6},
    {"c64", "C64", rows_c64, SDL_arraysize(rows_c64), 15.6},
    {"zx", "ZX Spectrum", rows_zx, SDL_arraysize(rows_zx), 15.6},
    {NULL, NULL, rows_pick, SDL_arraysize(rows_pick), 4.4},
    {NULL, NULL, rows_setup, SDL_arraysize(rows_setup), 4.4},
    {NULL, NULL, rows_pause, SDL_arraysize(rows_pause), 4.4},
    {NULL, NULL, rows_password, SDL_arraysize(rows_password), 10},
    {NULL, NULL, rows_symbols, SDL_arraysize(rows_symbols), 10},
};
enum {
  NLAYOUTS = SDL_arraysize(layouts) - 5,
  SETUPS,
  PAUSE,
  PASSWORD,
  SYMBOLS
};
_Static_assert(SDL_arraysize(rows_password) == SDL_arraysize(rows_symbols),
               "both password pages have the same height");
_Static_assert(NLAYOUTS == SDL_arraysize(row_pick), "one row for each layout");
static int layout, picked_from;

static int has_bar(void) { return layout < NLAYOUTS; }

static double opacity = 0.8;
static int opacity_changed, bar_drag;
static double pointer_x, pointer_y;

static void layout_load(void);
static int is_dosbox(int pid);
static int is_setup(void);
static int env_value(int pid, const char *name, char *out, size_t size);
static void open_pause(void);
static void state_save(void);
static void state_quit(void);
static void speed_step(int dir);
static void state_load(void);

static const char *default_items[] = {
    "tinysurf",         "tinyhat-dosbox", "tinyhat-play",  "littlegptracker",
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

static int mode = IDLE, game_keys, shift_latched, ctrl_latched, cbm_latched,
           alt_latched, super_latched;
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
static int menu_stepped;
static int start_down, back_down, combo, restarting, shoulder_down[2],
    close_pid;
static uint64_t close_at;
static int left_down, right_down, middle_down, chord_role = -1, chord_used;
static uint64_t chord_at;
static double speed_ramp, scroll_acc;
static int shoulder_slow[2];
static uint64_t shoulder_at[2];
static uint64_t repeat_at;
static int repeat_dir = -1;
static int hotplug_pumps;

static int timer_fd = -1, notify_fd = -1, runtime_wd = -1;
static char focus_path[512];
static int focus_pid, focus_game, focus_padkeys, focus_handheld, focus_menu;
static int top_held[4], top_many, top_combo, top_esc;
static uint64_t fullscreen_pressed;
enum { PAD_L2 = SDL_GAMEPAD_BUTTON_COUNT, PAD_R2, PAD_STICK, PAD_KEYS };
static int padkey_sent[PAD_KEYS], stick_key;
static int extra_key[PAD_KEYS];
static int extra_role[4];
static int hint, paused_pid, saving_pid, speed_pid, speed_steps;
static uint64_t saving_until;
static char state_path[512];
static struct timespec state_before;
static uint64_t hint_until;
static char hint_text[2][160];
enum { REMAP_OFF, REMAP_BUTTON, REMAP_KEY };
static int remap, remap_button, remap_role, remap_pid;
static char pad_name[64];
static uint64_t pad_use_checked;
static int pad_use_cached;
enum { KEEP, CLOSING, TAKEN, SWITCHING, SWITCHED };
static int control;
static uint64_t control_until;

static int asking, ask_hidden, ask_min, ask_layout;
static char ask_prompt[160], ask_text[128];
static int listen_fd = -1, ask_fd = -1;
static uint64_t pad_used_at;

static uint64_t now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

static int row_first(void) { return game_keys && !remap ? 0 : 1; }

static int lines_above(void) { return asking ? 2 : remap != 0; }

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
  } names[] = {{3, KEY_ESC, "Run/Stop"},
               {3, KEY_PAGEUP, "Restore"},
               {3, KEY_HOME, "Clr/Home"},
               {3, KEY_INSERT, "Inst"},
               {3, LATCH_CBM, "C="},
               {3, LATCH_CTRL, "Ctrl"},
               {3, SYM('\\'), "£"},
               {3, KEY_END, "←"},
               {3, KEY_PAGEDOWN, "↑"},
               {3, KEY_F1, "F1"},
               {3, KEY_F3, "F3"},
               {3, KEY_F5, "F5"},
               {3, KEY_F7, "F7"},
               {4, KEY_LEFTSHIFT, "Caps Shift"},
               {4, LATCH_CTRL, "Symbol Shift"},
               {4, KEY_ESC, "Edit"},
               {4, KEY_TAB, "Extend"},
               {4, KEY_BACKSPACE, "Delete"}};
  for (size_t i = 0; i < SDL_arraysize(names); i++)
    if (names[i].layout == layout && names[i].code == code) {
      snprintf(out, size, "%s", names[i].label);
      return;
    }
  if (code >= PICK_LAYOUT && code < PICK_LAYOUT + NLAYOUTS) {
    int i = code - PICK_LAYOUT;
    snprintf(out, size, "%s%s", i == picked_from ? "✓ " : "", layouts[i].name);
    return;
  }
  if (code >= PICK_SETUP && code < PICK_SETUP + (int)SDL_arraysize(setups)) {
    int i = code - PICK_SETUP;
    snprintf(out, size, "%s",
             !i && !is_dosbox(focus_pid) ? "Gamepad" : setups[i].name);
    return;
  }
  switch (code) {
  case ACT_SYMBOLS:
    snprintf(out, size, layout == SYMBOLS ? "abc" : "#+=");
    return;
  case ACT_HIDE:
    snprintf(out, size, ask_hidden ? "Show" : "Hide");
    return;
  case ACT_DONE:
    snprintf(out, size, "Done");
    return;
  case ACT_LAYOUT:
    snprintf(out, size, "%s", k->w < 2 ? "⌨" : "⌨ Layout");
    return;
  case ACT_BREAK:
    snprintf(out, size, "Break");
    return;
  case ACT_BACK:
    snprintf(out, size, layout == PAUSE ? "Continue" : "Back to game");
    return;
  case ACT_BUTTONS:
    snprintf(out, size, "Map keys");
    return;
  case ACT_MENU:
    snprintf(out, size, "Action menu");
    return;
  case ACT_SAVE:
    snprintf(out, size, "Save");
    return;
  case ACT_LOAD:
    snprintf(out, size,
             access(state_path, R_OK) == 0 ? "Load" : "Nothing saved");
    return;
  case ACT_SLOWER:
  case ACT_FASTER: {
    int n = code == ACT_FASTER ? speed_steps : -speed_steps;
    const char *name = code == ACT_FASTER ? "Faster" : "Slower";
    if (n > 0)
      snprintf(out, size, "%s %d", name, n);
    else
      snprintf(out, size, "%s", name);
    return;
  }
  case ACT_KEYBOARD:
    snprintf(out, size, "Keyboard");
    return;
  case ACT_SAVEQUIT:
    snprintf(out, size, "Save and close");
    return;
  case LATCH_CTRL:
    snprintf(out, size, "Ctrl");
    return;
  case LATCH_ALT:
    snprintf(out, size, "Alt");
    return;
  case LATCH_SUPER:
    snprintf(out, size, "Super");
    return;
  case ACT_CLOSE:
    snprintf(out, size, "Close window");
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
    int c = code - SYM(0);
    snprintf(out, size, "%c", shift_latched ? toupper(c) : c);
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

static double fit_text(cairo_t *cr, const char *text, double size,
                       double width) {
  cairo_text_extents_t e;
  cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL,
                         CAIRO_FONT_WEIGHT_BOLD);
  cairo_set_font_size(cr, size);
  cairo_text_extents(cr, text, &e);
  return e.width > width ? fmax(size * width / e.width, fmin(size, 8)) : size;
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
    text_centered(cr, s, x, y, fit_text(cr, s, size, maxw), 1);
    return;
  }
  char first[128];
  snprintf(first, sizeof first, "%.*s", (int)(mid - s), s);
  size =
      fmin(fit_text(cr, first, size, maxw), fit_text(cr, mid + 1, size, maxw));
  text_centered(cr, first, x, y - size * 0.62, size, 1);
  text_centered(cr, mid + 1, x, y + size * 0.62, size, 1);
}

static double text_size(double size) {
  return fmax(size * zoom, fmin(size, MIN_TEXT));
}

static void draw_menu(cairo_t *cr) {
  double c = MENU_SIZE / 2.0, ro = c - 4, ri = fmax(74 * zoom, 40),
         line = fmax(18 * zoom, 11);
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
    text_wrapped(cr, items[i].name, c + cos(a) * r, c + sin(a) * r,
                 text_size(14), 2 * r * sin(step / 2) - 16 * zoom);
  }
  cairo_new_path(cr);
  cairo_arc(cr, c, c, ri - 6 * zoom, 0, 2 * M_PI);
  cairo_set_source_rgba(cr, 0.08, 0.08, 0.10, 0.88);
  cairo_fill(cr);
  cairo_set_source_rgba(cr, 1, 1, 1, 0.9);
  double small = text_size(13);
  text_centered(cr, window_menu ? "B Do" : "B Open", c, c - 1.5 * line, small,
                0);
  text_centered(cr, "A Back", c, c - 0.5 * line, small, 0);
  text_centered(cr, window_menu ? "X Close" : "X Window", c, c + 0.5 * line,
                small, 0);
  if (!window_menu)
    text_centered(cr, "Y Keys", c, c + 1.5 * line, small, 0);
}

static double key_unit(void) {
  double unit = ((surf_w - BAR_W) - 2.0 * PAD_EDGE) / layouts[layout].cols;
  return unit > 64 ? 64 : unit;
}

static double row_width(int r, double unit) {
  double w = 0;
  for (int c = 0; c < layouts[layout].rows[r].n; c++)
    w += key_at(r, c)->w * unit;
  return w;
}

static double key_x(int r, int c, double unit) {
  double x = (surf_w - BAR_W - row_width(r, unit)) / 2;
  for (int i = 0; i < c; i++)
    x += key_at(r, i)->w * unit;
  return x;
}

static void draw_bar(cairo_t *cr) {
  double x = surf_w - BAR_W - 1, top = PAD_EDGE + 16 * zoom,
         h = surf_h - 2 * top, y = top + (1 - opacity) / 0.85 * (h - THUMB_H);
  rounded(cr, x - 5 * zoom, 2, BAR_W + 4 * zoom, surf_h - 4, 8 * zoom);
  cairo_set_source_rgba(cr, 0.06, 0.22, 0.22, 0.95);
  cairo_fill(cr);
  cairo_rectangle(cr, x + 4 * zoom, top, 8 * zoom, h);
  cairo_set_source_rgba(cr, 0.07, 0.39, 0.37, 1);
  cairo_fill(cr);
  cairo_rectangle(cr, x + 4 * zoom, y, 8 * zoom, THUMB_H);
  cairo_set_source_rgba(cr, 0.16, 0.72, 0.69, 1);
  cairo_fill(cr);
  cairo_set_source_rgba(cr, 1, 1, 1, 1);
  text_centered(cr, "R", x + 8 * zoom, PAD_EDGE + 5 * zoom, text_size(12), 1);
  text_centered(cr, "L", x + 8 * zoom, surf_h - PAD_EDGE - 5 * zoom,
                text_size(12), 1);
}

static const struct {
  const char *name, *label;
  int b;
} pad_buttons[] = {
    {"south", "Lower button", SDL_GAMEPAD_BUTTON_SOUTH},
    {"east", "Right button", SDL_GAMEPAD_BUTTON_EAST},
    {"west", "Left button", SDL_GAMEPAD_BUTTON_WEST},
    {"north", "Upper button", SDL_GAMEPAD_BUTTON_NORTH},
    {"start", "Start", SDL_GAMEPAD_BUTTON_START},
    {"back", "Select", SDL_GAMEPAD_BUTTON_BACK},
    {"l", "L", SDL_GAMEPAD_BUTTON_LEFT_SHOULDER},
    {"r", "R", SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER},
    {"l2", "L2", PAD_L2},
    {"r2", "R2", PAD_R2},
    {"lstick", "Left stick", SDL_GAMEPAD_BUTTON_LEFT_STICK},
    {"rstick", "Right stick", SDL_GAMEPAD_BUTTON_RIGHT_STICK},
    {"up", "Up", SDL_GAMEPAD_BUTTON_DPAD_UP},
    {"down", "Down", SDL_GAMEPAD_BUTTON_DPAD_DOWN},
    {"left", "Left", SDL_GAMEPAD_BUTTON_DPAD_LEFT},
    {"right", "Right", SDL_GAMEPAD_BUTTON_DPAD_RIGHT},
};
static const char role_names[NROLES][2] = {
    [RA] = "a", [RB] = "b", [RX] = "x", [RY] = "y"};

static const char *button_label(void) {
  static const char labels[NROLES][2] = {
      [RA] = "A", [RB] = "B", [RX] = "X", [RY] = "Y"};
  if (remap_role >= 0)
    return labels[remap_role];
  for (size_t i = 0; i < SDL_arraysize(pad_buttons); i++)
    if (pad_buttons[i].b == remap_button)
      return pad_buttons[i].label;
  return "This button";
}

static int ask_short(void) { return (int)strlen(ask_text) < ask_min; }

static void draw_asking(cairo_t *cr) {
  double unit = key_unit(), w = row_width(1, unit) - CAP_GAP,
         x = key_x(1, 0, unit) + CAP_GAP / 2.0,
         y = PAD_EDGE + CAP_H + CAP_GAP - 6 * zoom, size = text_size(18);
  char shown[3 * sizeof ask_text] = "", help[160];
  cairo_set_source_rgba(cr, 1, 1, 1, 1);
  text_centered(cr, ask_prompt, surf_w / 2.0, PAD_EDGE + CAP_H / 2.0,
                fit_text(cr, ask_prompt, text_size(16), w), 1);
  rounded(cr, x, y, w, CAP_H, 8 * zoom);
  cairo_set_source_rgba(cr, 0.02, 0.02, 0.03, 1);
  cairo_fill_preserve(cr);
  cairo_set_source_rgba(cr, 0.16, 0.72, 0.69, 1);
  cairo_set_line_width(cr, 1.5);
  cairo_stroke(cr);
  if (ask_hidden)
    for (size_t i = 0; ask_text[i]; i++)
      strcat(shown, "•");
  else
    strcpy(shown, ask_text);
  cairo_font_extents_t f;
  cairo_text_extents_t e;
  cairo_select_font_face(cr, "monospace", CAIRO_FONT_SLANT_NORMAL,
                         CAIRO_FONT_WEIGHT_NORMAL);
  cairo_set_font_size(cr, size);
  cairo_font_extents(cr, &f);
  cairo_text_extents(cr, shown, &e);
  double pad = 10 * zoom, room = w - 2 * pad - 3,
         tx = x + pad + fmin(0, room - e.x_advance);
  cairo_save(cr);
  cairo_rectangle(cr, x + pad / 2, y, w - pad, CAP_H);
  cairo_clip(cr);
  cairo_set_source_rgba(cr, 1, 1, 1, 1);
  cairo_move_to(cr, tx, y + (CAP_H + f.ascent - f.descent) / 2);
  cairo_show_text(cr, shown);
  cairo_set_source_rgba(cr, 0.16, 0.72, 0.69, 1);
  cairo_rectangle(cr, tx + e.x_advance + 1, y + CAP_H * 0.2, 2, CAP_H * 0.6);
  cairo_fill(cr);
  cairo_restore(cr);
  explicit_bzero(shown, sizeof shown);
  char done[32] = "Start Done";
  if (ask_short())
    snprintf(done, sizeof done, "At least %d characters", ask_min);
  snprintf(help, sizeof help,
           "B Type   A Delete   Select Shift   L/R #+=   Y Cancel   %s", done);
  cairo_set_source_rgba(cr, 1, 1, 1, 0.8);
  text_centered(cr, help, surf_w / 2.0,
                PAD_EDGE + (2 + nrows() + 0.4) * (CAP_H + CAP_GAP),
                fit_text(cr, help, text_size(13), w), 0);
}

static void draw_keys(cairo_t *cr) {
  cairo_push_group(cr);
  double unit = key_unit();
  rounded(cr, 2, 0, surf_w - (has_bar() ? BAR_W + 10 * zoom : 4), surf_h,
          14 * zoom);
  cairo_set_source_rgba(cr, 0.08, 0.08, 0.10, 0.92);
  cairo_fill(cr);
  if (asking)
    draw_asking(cr);
  if (remap) {
    char text[128];
    if (remap == REMAP_BUTTON)
      snprintf(text, sizeof text,
               layouts[layout].cols < 10
                   ? "Press the button to change"
                   : "Press the button to change (Start+Select cancels)");
    else
      snprintf(text, sizeof text,
               layouts[layout].cols < 10
                   ? "New key for %s"
                   : "New key for %s (B picks, X default, A cancel)",
               button_label());
    cairo_set_source_rgba(cr, 1, 1, 1, 1);
    text_centered(cr, text, (surf_w - BAR_W) / 2.0, PAD_EDGE + CAP_H / 2.0,
                  fit_text(cr, text, text_size(16), row_width(1, unit)), 1);
  }
  for (int i = 0; i < nrows(); i++) {
    int r = row_first() + i;
    double y = PAD_EDGE + (i + lines_above()) * (CAP_H + CAP_GAP);
    for (int c = 0; c < layouts[layout].rows[r].n; c++) {
      const keydef *k = key_at(r, c);
      double x = key_x(r, c, unit), w = k->w * unit - CAP_GAP;
      rounded(cr, x + CAP_GAP / 2.0, y, w, CAP_H, 8 * zoom);
      int on = r == key_row && c == key_col;
      if (on)
        cairo_set_source_rgba(cr, 0.86, 0.24, 0.31, 0.95);
      else if ((k->code == KEY_LEFTSHIFT && shift_latched) ||
               (k->code == LATCH_CTRL && ctrl_latched) ||
               (k->code == LATCH_CBM && cbm_latched) ||
               (k->code == LATCH_ALT && alt_latched) ||
               (k->code == LATCH_SUPER && super_latched))
        cairo_set_source_rgba(cr, 1, 1, 1, 0.35);
      else
        cairo_set_source_rgba(cr, 1, 1, 1, k->code < 0 ? 0.24 : 0.15);
      cairo_fill(cr);
      char label[64];
      key_label(k, label, sizeof label);
      cairo_set_source_rgba(cr, 1, 1, 1,
                            k->code == ACT_DONE && ask_short() ? 0.4 : 1);
      double size = text_size(strlen(label) > 4 ? 13 : 17);
      cairo_text_extents_t e;
      cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL,
                             k->code < 0 ? CAIRO_FONT_WEIGHT_BOLD
                                         : CAIRO_FONT_WEIGHT_NORMAL);
      cairo_set_font_size(cr, size);
      cairo_text_extents(cr, label, &e);
      if (e.width > w - 8 * zoom)
        size = size * (w - 8 * zoom) / e.width;
      if (label[0] > ' ' && !label[1]) {
        cairo_font_extents_t f;
        cairo_font_extents(cr, &f);
        cairo_move_to(cr, x + CAP_GAP / 2.0 + (w - e.x_advance) / 2,
                      y + (CAP_H + f.ascent - f.descent) / 2);
        cairo_show_text(cr, label);
      } else
        text_centered(cr, label, x + CAP_GAP / 2.0 + w / 2, y + CAP_H / 2.0,
                      size, k->code < 0);
    }
  }
  cairo_pop_group_to_source(cr);
  cairo_paint_with_alpha(cr, has_bar() ? opacity : asking ? 1 : 0.9);
  if (has_bar())
    draw_bar(cr);
}

static void draw_hint(cairo_t *cr) {
  double line = 24 * zoom;
  int two = hint_text[1][0] != 0;
  rounded(cr, 0, 0, surf_w, surf_h, 12 * zoom);
  cairo_set_source_rgba(cr, 0.08, 0.08, 0.10, 0.92);
  cairo_fill(cr);
  cairo_set_source_rgba(cr, 1, 1, 1, 1);
  for (int i = 0; i <= two; i++)
    text_centered(
        cr, hint_text[i], surf_w / 2.0, surf_h / 2.0 + (i - two / 2.0) * line,
        fit_text(cr, hint_text[i], text_size(15), surf_w - 20 * zoom), 1);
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
  if (hint)
    draw_hint(cr);
  else if (mode == MENU)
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

static void opacity_path(char *path, size_t size) {
  const char *cfg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
  if (cfg && *cfg)
    snprintf(path, size, "%s/tinyhat/onscreen-opacity", cfg);
  else
    snprintf(path, size, "%s/.config/tinyhat/onscreen-opacity",
             home ? home : "");
}

static void set_opacity(double v) {
  if (!has_bar())
    return;
  v = v < 0.15 ? 0.15 : v > 1 ? 1 : v;
  if (v == opacity)
    return;
  opacity = v;
  opacity_changed = 1;
  draw();
}

static void opacity_load(void) {
  char path[512];
  int percent;
  opacity_path(path, sizeof path);
  FILE *f = fopen(path, "r");
  if (!f)
    return;
  if (fscanf(f, "%d", &percent) == 1 && percent >= 15 && percent <= 100)
    opacity = percent / 100.0;
  fclose(f);
}

static void opacity_save(void) {
  char path[512];
  if (!opacity_changed)
    return;
  opacity_changed = 0;
  opacity_path(path, sizeof path);
  char *slash = strrchr(path, '/');
  if (slash) {
    *slash = '\0';
    mkdir(path, 0755);
    *slash = '/';
  }
  FILE *f = fopen(path, "w");
  if (f) {
    fprintf(f, "%d\n", (int)lround(opacity * 100));
    fclose(f);
  }
}

static void resume_game(int sig) {
  if (paused_pid)
    kill(paused_pid, sig);
  paused_pid = 0;
}

static void resume_at_exit(void) { resume_game(SIGCONT); }

static void ask_answer(int ok) {
  if (ask_fd >= 0) {
    char reply[sizeof ask_text + 1];
    int n = snprintf(reply, sizeof reply, "%c%s", ok ? '+' : '-',
                     ok ? ask_text : "");
    send(ask_fd, reply, (size_t)n, MSG_NOSIGNAL | MSG_DONTWAIT);
    explicit_bzero(reply, sizeof reply);
    close(ask_fd);
  }
  ask_fd = -1;
  asking = 0;
  layout = ask_layout;
  explicit_bzero(ask_text, sizeof ask_text);
}

static void close_overlay(void) {
  if (asking)
    ask_answer(0);
  opacity_save();
  resume_game(SIGCONT);
  bar_drag = 0;
  if (layer_surface)
    zwlr_layer_surface_v1_destroy(layer_surface);
  if (surface)
    wl_surface_destroy(surface);
  layer_surface = NULL;
  surface = NULL;
  configured = 0;
  hint = 0;
  mode = IDLE;
  shift_latched = ctrl_latched = cbm_latched = alt_latched = super_latched = 0;
  repeat_dir = -1;
}

static void fit_screen(int m) {
  char path[512];
  int w = 0, h = 0;
  const char *rt = getenv("XDG_RUNTIME_DIR");
  snprintf(path, sizeof path, "%s/tinyhat-usable", rt ? rt : "");
  FILE *f = fopen(path, "r");
  zoom = 1;
  if (!f)
    return;
  if (fscanf(f, "%d %d", &w, &h) == 2 && w > 0 && h > 0)
    zoom = m == MENU ? fmin(w, h) / 440.0 : fmin(w / 600.0, h / 400.0);
  fclose(f);
  zoom = fmin(1, fmax(zoom, 0.45));
}

static void open_overlay(int m) {
  if (!layer_shell || !compositor || !shm)
    return;
  close_overlay();
  fit_screen(m);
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
    int narrow = layouts[layout].cols < 10, centered = layout == PAUSE;
    surf_w =
        narrow ? (int)(layouts[layout].cols * 52 * zoom) + 2 * PAD_EDGE + BAR_W
               : 0;
    int help = layout == PASSWORD ? CAP_H : 0;
    surf_h = 2 * PAD_EDGE +
             (nrows() + (help ? 2 : lines_above())) * (CAP_H + CAP_GAP) -
             CAP_GAP + help;
    zwlr_layer_surface_v1_set_size(layer_surface, (uint32_t)surf_w,
                                   (uint32_t)surf_h);
    zwlr_layer_surface_v1_set_anchor(
        layer_surface,
        centered ? 0
                 : ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                       (narrow ? 0 : ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT) |
                       ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    zwlr_layer_surface_v1_set_margin(layer_surface, 0, 8, 8, 8);
  }
  wl_surface_commit(surface);
}

static void code_label(int code, char *out, size_t size) {
  keydef k = {.code = code};
  if (code >> 16) {
    char a[32], b[32];
    code_label(code & 0xffff, a, sizeof a);
    code_label(code >> 16, b, sizeof b);
    snprintf(out, size, "%s+%s", a, b);
    return;
  }
  if (code == KEY_LEFTCTRL)
    snprintf(out, size, "Ctrl");
  else if (code == KEY_LEFTALT)
    snprintf(out, size, "Alt");
  else
    key_label(&k, out, size);
}

static int hint_is_new(void) {
  char path[512], line[80];
  const char *state = getenv("XDG_STATE_HOME"), *home = getenv("HOME");
  if (state && *state)
    snprintf(path, sizeof path, "%s", state);
  else
    snprintf(path, sizeof path, "%s/.local/state", home ? home : "");
  mkdir(path, 0755);
  size_t n = strlen(path);
  snprintf(path + n, sizeof path - n, "/tinyhat");
  mkdir(path, 0755);
  n = strlen(path);
  snprintf(path + n, sizeof path - n, "/pad-hints");
  FILE *f = fopen(path, "a+");
  if (!f)
    return 0;
  rewind(f);
  int found = 0;
  while (!found && fgets(line, sizeof line, f)) {
    line[strcspn(line, "\n")] = '\0';
    found = !strcmp(line, pad_name);
  }
  if (!found)
    fprintf(f, "%s\n", pad_name);
  fclose(f);
  return !found;
}

static void open_hint(int ms);

static void show_hint(void) {
  static const struct {
    int role, code;
  } keys[] = {{RB, KEY_ENTER}, {RA, KEY_SPACE}, {RX, KEY_F10}, {RY, KEY_TAB}};
  size_t n = 0;
  int setup = is_setup(), dos = is_dosbox(focus_pid);
  if (mode != IDLE || !npads || !layer_shell || !pad_name[0] ||
      (!dos && !focus_padkeys) || (dos && !strncmp(pad_name, "dosbox", 6)) ||
      (!setup && !hint_is_new()))
    return;
  hint_text[0][0] = hint_text[1][0] = '\0';
  if (focus_padkeys)
    for (size_t i = 0; i < SDL_arraysize(keys) && n < sizeof hint_text[0];
         i++) {
      char label[32];
      int r = keys[i].role, b = pads[0].role[r],
          code = extra_role[r]                            ? extra_role[r]
                 : b >= 0 && b < PAD_KEYS && extra_key[b] ? extra_key[b]
                                                          : keys[i].code;
      code_label(code, label, sizeof label);
      n += (size_t)snprintf(hint_text[0] + n, sizeof hint_text[0] - n,
                            "%s%c: %s", i ? "   " : "", "ABXY"[r], label);
    }
  else
    snprintf(hint_text[0], sizeof hint_text[0], "The gamepad is a joystick");
  snprintf(hint_text[1], sizeof hint_text[1], "%s",
           setup ? "Sound Blaster 16, port 220, IRQ 7, DMA 1 and 5"
                 : "Start+Select: Menu and Map keys");
  open_hint(setup ? 8000 : 4000);
}

static void open_hint(int ms) {
  if (!layer_shell || !compositor || !shm)
    return;
  close_overlay();
  fit_screen(KEYS);
  surface = wl_compositor_create_surface(compositor);
  if (compositor_version >= 6)
    wl_surface_add_listener(surface, &surface_listener, NULL);
  struct wl_region *none = wl_compositor_create_region(compositor);
  wl_surface_set_input_region(surface, none);
  wl_region_destroy(none);
  layer_surface = zwlr_layer_shell_v1_get_layer_surface(
      layer_shell, surface, NULL, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY,
      "tinyhat-onscreen");
  zwlr_layer_surface_v1_add_listener(layer_surface, &layer_listener, NULL);
  surf_w = (int)(460 * zoom);
  surf_h = (int)(64 * zoom);
  zwlr_layer_surface_v1_set_size(layer_surface, (uint32_t)surf_w,
                                 (uint32_t)surf_h);
  zwlr_layer_surface_v1_set_anchor(layer_surface,
                                   ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM);
  zwlr_layer_surface_v1_set_margin(layer_surface, 0, 0, 12, 0);
  hint = 1;
  hint_until = now_ms() + (uint64_t)ms;
  wl_surface_commit(surface);
}

static void open_keys(int in_game) {
  game_keys = in_game;
  remap = REMAP_OFF;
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

static void run_shell(const char *cmd) {
  pid_t pid = fork();
  if (pid == 0) {
    signal(SIGCHLD, SIG_DFL);
    setsid();
    execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
    _exit(127);
  }
}

static void launch(const char *exec) {
  char cmd[700];
  snprintf(cmd, sizeof cmd, "exec tinyhat-run -l %s", exec);
  run_shell(cmd);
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
  if (layout >= NLAYOUTS)
    layout = picked_from < NLAYOUTS ? picked_from : 0;
  layout_path(path, sizeof path);
  FILE *f = fopen(path, "r");
  if (!f)
    return;
  if (!fgets(line, sizeof line, f))
    line[0] = '\0';
  fclose(f);
  line[strcspn(line, "\r\n")] = '\0';
  for (int i = 0; i < NLAYOUTS; i++)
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
    hotkey(KEY_LEFTALT, KEY_LEFTSHIFT, 0, KEY_M);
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
    hotkey(KEY_LEFTALT, KEY_LEFTSHIFT, 0, KEY_T);
    break;
  }
}

static void load_window_items(void) {
  window_menu = 1;
  nitems = (int)SDL_arraysize(window_items);
  memcpy(items, window_items, sizeof window_items);
  menu_sel = -1;
}

static void open_window_menu(void) {
  load_window_items();
  draw();
}

static void handheld_hotkey(int m1, int m2, int code) {
  if (mode != IDLE) {
    close_overlay();
    wl_display_roundtrip(dpy);
  }
  hotkey(m1, m2, 0, code);
  wl_display_flush(dpy);
}

static void take_control(void);

static int env_has(int pid, const char *var);

static void close_game(void) {
  close_overlay();
  take_control();
  wl_display_roundtrip(dpy);
  hotkey(KEY_LEFTALT, KEY_LEFTSHIFT, 0, KEY_W);
  wl_display_flush(dpy);
  close_pid = env_has(focus_pid, "TINYHAT_GAME=1") ||
                      env_has(focus_pid, "TINYHAT_GAME=low")
                  ? focus_pid
                  : 0;
  close_at = now_ms() + 2500;
}

static void remap_start(void);
static void pick_setup(int i);

static void pick_layout(int i) {
  layout = i;
  if (i != picked_from)
    layout_save();
  key_row = layouts[layout].n > 6 ? 3 : 2;
  key_col = 1;
  open_overlay(KEYS);
}

static void ask_open(int fd, const char *prompt, int min, const char *text) {
  int before = layout < NLAYOUTS ? layout : 0;
  game_keys = 0;
  remap = REMAP_OFF;
  close_overlay();
  layout = PASSWORD;
  key_row = 2;
  key_col = 0;
  open_overlay(KEYS);
  if (mode != KEYS) {
    layout = before;
    close(fd);
    return;
  }
  ask_layout = before;
  ask_fd = fd;
  ask_min = min;
  ask_hidden = 0;
  snprintf(ask_prompt, sizeof ask_prompt, "%s", prompt);
  snprintf(ask_text, sizeof ask_text, "%s", text);
  asking = 1;
}

static void ask_done(void) {
  if (ask_short())
    return;
  ask_answer(1);
  close_overlay();
}

static void ask_delete(void) {
  size_t n = strlen(ask_text);
  if (n)
    ask_text[n - 1] = '\0';
  draw();
}

static void ask_add(int c) {
  size_t n = strlen(ask_text);
  if (n + 1 < sizeof ask_text) {
    ask_text[n] = (char)(shift_latched ? toupper(c) : c);
    ask_text[n + 1] = '\0';
  }
  shift_latched = 0;
  draw();
}

static void ask_page(void) {
  double unit = key_unit(),
         x = key_x(key_row, key_col, unit) +
             key_at(key_row, key_col)->w * unit / 2,
         best = 1e9;
  layout = layout == SYMBOLS ? PASSWORD : SYMBOLS;
  shift_latched = 0;
  for (int c = 0; c < layouts[layout].rows[key_row].n; c++) {
    double d =
        fabs(key_x(key_row, c, unit) + key_at(key_row, c)->w * unit / 2 - x);
    if (d < best) {
      best = d;
      key_col = c;
    }
  }
  draw();
}

static void ask_press(void) {
  int code = key_at(key_row, key_col)->code;
  switch (code) {
  case ACT_SYMBOLS:
    ask_page();
    return;
  case ACT_HIDE:
    ask_hidden = !ask_hidden;
    draw();
    return;
  case ACT_DONE:
    ask_done();
    return;
  case KEY_LEFTSHIFT:
    shift_latched = !shift_latched;
    draw();
    return;
  case KEY_BACKSPACE:
    ask_delete();
    return;
  case KEY_SPACE:
    ask_add(' ');
    return;
  }
  if (code >= SYM(0))
    ask_add(code - SYM(0));
}

static void ask_button(SDL_GamepadButton b, int role) {
  if (role == RB)
    ask_press();
  else if (role == RA)
    ask_delete();
  else if (role == RX)
    ask_add(' ');
  else if (role == RY)
    close_overlay();
  else if (b == SDL_GAMEPAD_BUTTON_START)
    ask_done();
  else if (b == SDL_GAMEPAD_BUTTON_LEFT_SHOULDER ||
           b == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER)
    ask_page();
  else if (b == SDL_GAMEPAD_BUTTON_BACK && layout == PASSWORD) {
    shift_latched = !shift_latched;
    draw();
  }
}

static int socket_address(struct sockaddr_un *a) {
  *a = (struct sockaddr_un){.sun_family = AF_UNIX};
  int n = snprintf(a->sun_path, sizeof a->sun_path, "%s/tinyhat-onscreen.sock",
                   getenv("XDG_RUNTIME_DIR"));
  return n > 0 && n < (int)sizeof a->sun_path;
}

static void ask_listen(void) {
  struct sockaddr_un a;
  if (!socket_address(&a))
    return;
  unlink(a.sun_path);
  listen_fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
  if (listen_fd >= 0 && (bind(listen_fd, (struct sockaddr *)&a, sizeof a) ||
                         chmod(a.sun_path, 0600) || listen(listen_fd, 4))) {
    close(listen_fd);
    listen_fd = -1;
  }
}

static void ask_accept(void) {
  char msg[400];
  int fd = accept4(listen_fd, NULL, NULL, SOCK_CLOEXEC);
  if (fd < 0)
    return;
  struct timeval wait = {.tv_usec = 200000};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof wait);
  ssize_t n = recv(fd, msg, sizeof msg - 1, 0);
  if (n > 0) {
    msg[n] = '\0';
    char *text = msg + 1 + strcspn(msg + 1, "\n");
    if (*text)
      *text++ = '\0';
    if (msg[0] == '?') {
      int used = pad_used_at && now_ms() < pad_used_at + 2000;
      send(fd, used ? "+" : "-", 1, MSG_NOSIGNAL);
    } else if (!asking && msg[0] >= 'a') {
      ask_open(fd, msg + 1, msg[0] - 'a', text);
      fd = -1;
    }
  }
  explicit_bzero(msg, sizeof msg);
  if (fd >= 0)
    close(fd);
}

static int ask_running(const char *prompt, int min) {
  char msg[400] = "?", text[128] = "";
  struct sockaddr_un a;
  int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
  if (fd < 0 || !socket_address(&a) ||
      connect(fd, (struct sockaddr *)&a, sizeof a))
    return 2;
  if (prompt) {
    if (!isatty(STDIN_FILENO) && fgets(text, sizeof text, stdin))
      text[strcspn(text, "\n")] = '\0';
    snprintf(msg, sizeof msg, "%c%.150s\n%s", 'a' + min, prompt, text);
  }
  if (send(fd, msg, strlen(msg), MSG_NOSIGNAL) < 0)
    return 2;
  ssize_t n = recv(fd, msg, sizeof msg - 1, 0);
  if (n <= 0)
    return 2;
  msg[n] = '\0';
  if (msg[0] != '+')
    return 1;
  if (prompt)
    puts(msg + 1);
  return 0;
}

static void press_selected_key(void) {
  const keydef *k = key_at(key_row, key_col);
  if (k->code >= PICK_LAYOUT && k->code < PICK_LAYOUT + NLAYOUTS) {
    pick_layout(k->code - PICK_LAYOUT);
    return;
  }
  if (k->code >= PICK_SETUP &&
      k->code < PICK_SETUP + (int)SDL_arraysize(setups)) {
    pick_setup(k->code - PICK_SETUP);
    return;
  }
  switch (k->code) {
  case ACT_BACK:
    close_overlay();
    return;
  case ACT_BUTTONS:
    picked_from = layout;
    layout = SETUPS;
    key_row = 1;
    key_col = 0;
    open_overlay(KEYS);
    return;
  case ACT_MENU:
    load_window_items();
    open_overlay(MENU);
    return;
  case ACT_SAVE:
    state_save();
    return;
  case ACT_SAVEQUIT:
    state_quit();
    return;
  case ACT_LOAD:
    state_load();
    return;
  case ACT_SLOWER:
    speed_step(-1);
    return;
  case ACT_FASTER:
    speed_step(1);
    return;
  case ACT_KEYBOARD:
    open_keys(1);
    return;
  case ACT_CLOSE:
    close_game();
    return;
  case ACT_CTRLSPACE2:
    hotkey(KEY_LEFTCTRL, 0, 0, KEY_SPACE);
    hotkey(KEY_LEFTCTRL, 0, 0, KEY_SPACE);
    return;
  case ACT_LAYOUT:
    picked_from = layout;
    layout = NLAYOUTS;
    shift_latched = ctrl_latched = cbm_latched = alt_latched = super_latched =
        0;
    key_row = 1 + picked_from;
    key_col = 0;
    open_overlay(KEYS);
    return;
  case LATCH_CTRL:
    ctrl_latched = !ctrl_latched;
    draw();
    return;
  case LATCH_ALT:
    alt_latched = !alt_latched;
    draw();
    return;
  case LATCH_SUPER:
    super_latched = !super_latched;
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
  if (alt_latched)
    send_key(KEY_LEFTALT, 1);
  if (super_latched)
    send_key(KEY_LEFTMETA, 1);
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
  if (super_latched)
    send_key(KEY_LEFTMETA, 0);
  if (alt_latched)
    send_key(KEY_LEFTALT, 0);
  if (ctrl_latched)
    send_key(KEY_LEFTCTRL, 0);
  if (shift_latched || ctrl_latched || cbm_latched || alt_latched ||
      super_latched) {
    shift_latched = ctrl_latched = cbm_latched = alt_latched = super_latched =
        0;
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

static int owns_pad(int pid) { return is_wine(pid) || fds_use_pad(pid); }

static int app_owns_pad(void) {
  if (!focus_pid)
    return 0;
  if (!focus_game && (control == TAKEN || focus_handheld))
    return 0;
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
    if (mark[i] &&
        (pids[i] == focus_pid ||
         (control != SWITCHED && !env_has(pids[i], "TINYHAT_GAME=1"))))
      pad_use_cached = owns_pad(pids[i]);
  pad_use_checked = t;
  return pad_use_cached;
}

static int env_has(int pid, const char *var) {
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
    if (!strcmp(buf + i, var))
      return 1;
  return 0;
}

static int key_named(const char *n, size_t len) {
  static const struct {
    const char *name;
    int code;
  } names[] = {
      {"ctrl", KEY_LEFTCTRL},
      {"alt", KEY_LEFTALT},
      {"shift", KEY_LEFTSHIFT},
      {"enter", KEY_ENTER},
      {"esc", KEY_ESC},
      {"space", KEY_SPACE},
      {"tab", KEY_TAB},
      {"backspace", KEY_BACKSPACE},
      {"up", KEY_UP},
      {"down", KEY_DOWN},
      {"left", KEY_LEFT},
      {"right", KEY_RIGHT},
      {"f1", KEY_F1},
      {"f2", KEY_F2},
      {"f3", KEY_F3},
      {"f4", KEY_F4},
      {"f5", KEY_F5},
      {"f6", KEY_F6},
      {"f7", KEY_F7},
      {"f8", KEY_F8},
      {"f9", KEY_F9},
      {"f10", KEY_F10},
      {"f11", KEY_F11},
      {"f12", KEY_F12},
      {"pageup", KEY_PAGEUP},
      {"pagedown", KEY_PAGEDOWN},
      {"keyboard", KEY_KEYBOARD},
  };
  const char *plus = memchr(n, '+', len);
  if (plus) {
    int a = key_named(n, (size_t)(plus - n)),
        b = key_named(plus + 1, len - (size_t)(plus + 1 - n));
    return a && b && !(b >> 16) ? BOTH(a, b) : 0;
  }
  if (len > 1 && len < 5 && *n == '#')
    return atoi(n + 1) & 0x2ff;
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
  for (size_t i = 0; i < SDL_arraysize(pad_buttons); i++)
    if (strlen(pad_buttons[i].name) == len &&
        !strncasecmp(n, pad_buttons[i].name, len))
      return pad_buttons[i].b;
  return -1;
}

static int role_named(const char *n, size_t len) {
  if (len != 1)
    return -1;
  switch (*n | 32) {
  case 'a':
    return RA;
  case 'b':
    return RB;
  case 'x':
    return RX;
  case 'y':
    return RY;
  }
  return -1;
}

static void padkeys_release(void);

static void parse_pad_keys(const char *s) {
  while (*s) {
    size_t len = strcspn(s, " ,;\n");
    const char *eq = memchr(s, '=', len);
    if (eq) {
      size_t n = (size_t)(eq - s);
      int b = button_named(s, n), r = role_named(s, n),
          code = key_named(eq + 1, len - n - 1);
      if (b >= 0 && code)
        extra_key[b] = code;
      if (r >= 0 && code)
        extra_role[r] = code;
    } else if (len == 4 && !strncmp(s, "keys", 4)) {
      focus_padkeys = 1;
    } else if (len == 8 && !strncmp(s, "joystick", 8)) {
      memset(extra_key, 0, sizeof extra_key);
      memset(extra_role, 0, sizeof extra_role);
      focus_padkeys = 0;
    }
    s += len;
    s += strspn(s, " ,;\n");
  }
}

static int env_value(int pid, const char *name, char *out, size_t size) {
  char path[64];
  size_t len = strlen(name);
  snprintf(path, sizeof path, "/proc/%d/environ", pid);
  FILE *f = fopen(path, "r");
  if (!f)
    return 0;
  static char buf[65536];
  size_t n = fread(buf, 1, sizeof buf - 1, f);
  fclose(f);
  buf[n] = '\0';
  for (size_t i = 0; i < n; i += strlen(buf + i) + 1)
    if (!strncmp(buf + i, name, len) && buf[i + len] == '=') {
      snprintf(out, size, "%s", buf + i + len + 1);
      return 1;
    }
  return 0;
}

static void find_pad_name(int pid) {
  char path[64], exe[512] = "";
  pad_name[0] = '\0';
  if (!env_value(pid, "TINYHAT_PAD_NAME", exe, sizeof exe) || !exe[0]) {
    snprintf(path, sizeof path, "/proc/%d/%s", pid,
             is_wine(pid) ? "comm" : "exe");
    if (is_wine(pid)) {
      FILE *f = fopen(path, "r");
      if (f && !fgets(exe, sizeof exe, f))
        exe[0] = '\0';
      if (f)
        fclose(f);
    } else {
      ssize_t n = readlink(path, exe, sizeof exe - 1);
      exe[n > 0 ? n : 0] = '\0';
    }
  }
  exe[strcspn(exe, "\n")] = '\0';
  const char *base = strrchr(exe, '/');
  base = base ? base + 1 : exe;
  size_t n = 0;
  for (; base[n] && n + 1 < sizeof pad_name; n++)
    pad_name[n] = isalnum((unsigned char)base[n]) || strchr("._-", base[n])
                      ? (char)tolower((unsigned char)base[n])
                      : '_';
  pad_name[n] = '\0';
}

static void user_padkeys_path(char *path, size_t size) {
  const char *cfg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
  if (cfg && *cfg)
    snprintf(path, size, "%s/tinyhat/padkeys", cfg);
  else
    snprintf(path, size, "%s/.config/tinyhat/padkeys", home ? home : "");
}

static int line_is_for(const char *line, const char *name) {
  size_t len = strlen(name);
  return len && !strncmp(line, name, len) && line[len] == ':';
}

static int is_setup(void) {
  size_t len = strlen(pad_name);
  return len > 6 && !strcmp(pad_name + len - 6, "-setup");
}

static int line_is_like(const char *line) {
  size_t len = strcspn(line, ":");
  const char *rest = pad_name + len;
  return len && line[len] == ':' && !strncmp(line, pad_name, len) &&
         !isalnum((unsigned char)*rest) && !is_setup();
}

static int file_pad_keys(const char *path, int loose, char *out, size_t size) {
  char line[1024];
  size_t best = 0;
  FILE *f = fopen(path, "r");
  out[0] = '\0';
  while (f && fgets(line, sizeof line, f)) {
    size_t len = strcspn(line, ":");
    if ((loose ? line_is_like(line) : line_is_for(line, pad_name)) &&
        len >= best) {
      line[strcspn(line, "\r\n")] = '\0';
      snprintf(out, size, "%s", line + len + 1);
      best = len;
    }
  }
  if (f)
    fclose(f);
  return out[0] != '\0';
}

static void load_pad_keys(int pid) {
  char text[1024], path[512];
  memset(extra_key, 0, sizeof extra_key);
  memset(extra_role, 0, sizeof extra_role);
  focus_padkeys = 0;
  pad_name[0] = '\0';
  if (pid <= 0)
    return;
  find_pad_name(pid);
  if (file_pad_keys("/etc/tinyhat/padkeys", 1, text, sizeof text))
    parse_pad_keys(text);
  if (env_has(pid, "TINYHAT_PAD=keys"))
    focus_padkeys = 1;
  if (env_value(pid, "TINYHAT_PAD_KEYS", text, sizeof text))
    parse_pad_keys(text);
  user_padkeys_path(path, sizeof path);
  if (file_pad_keys(path, 0, text, sizeof text))
    parse_pad_keys(text);
}

static int is_dosbox(int pid) {
  char path[64], exe[512];
  snprintf(path, sizeof path, "/proc/%d/exe", pid);
  ssize_t n = readlink(path, exe, sizeof exe - 1);
  exe[n > 0 ? n : 0] = '\0';
  const char *base = strrchr(exe, '/');
  return base && !strncmp(base + 1, "dosbox", 6);
}

static void write_pad_keys(const char *path, const char *keys) {
  char tmp[520], dir[512], line[1024];
  snprintf(tmp, sizeof tmp, "%s.new", path);
  snprintf(dir, sizeof dir, "%s", path);
  *strrchr(dir, '/') = '\0';
  mkdir(dir, 0755);
  FILE *in = fopen(path, "r"), *f = fopen(tmp, "w");
  while (f && in && fgets(line, sizeof line, in))
    if (!line_is_for(line, pad_name))
      fputs(line, f);
  if (in)
    fclose(in);
  if (!f)
    return;
  if (*keys)
    fprintf(f, "%s:%s\n", pad_name, keys);
  int bad = ferror(f) | (fflush(f) != 0) | (fsync(fileno(f)) != 0);
  if ((fclose(f) != 0) | bad)
    unlink(tmp);
  else
    rename(tmp, path);
}

static void save_pad_key(int code) {
  char path[512], old[1024], out[1024] = "", name[16] = "";
  user_padkeys_path(path, sizeof path);
  if (remap_role >= 0)
    snprintf(name, sizeof name, "%s", role_names[remap_role]);
  else
    for (size_t i = 0; i < SDL_arraysize(pad_buttons); i++)
      if (pad_buttons[i].b == remap_button)
        snprintf(name, sizeof name, "%s", pad_buttons[i].name);
  size_t len = strlen(name), n = 0;
  file_pad_keys(path, 0, old, sizeof old);
  int keys = 0, others = 0;
  for (char *save, *w = strtok_r(old, " ", &save); w;
       w = strtok_r(NULL, " ", &save)) {
    if (!strncmp(w, name, len) && w[len] == '=')
      continue;
    keys |= !strcmp(w, "keys");
    others |= strcmp(w, "keys") != 0;
    n += (size_t)snprintf(out + n, sizeof out - n, " %s", w);
    if (n >= sizeof out - 32)
      return;
  }
  if (code) {
    if (!keys && !focus_padkeys &&
        (!owns_pad(remap_pid) || is_dosbox(remap_pid)))
      n += (size_t)snprintf(out + n, sizeof out - n, " keys");
    snprintf(out + n, sizeof out - n, " %s=#%d", name, code);
    others = 1;
  }
  write_pad_keys(path, others ? out : "");
}

static int has_state(int pid) {
  return pid > 0 && is_dosbox(pid) &&
         env_value(pid, "DOSBOX_STATE_FILE", state_path, sizeof state_path) &&
         state_path[0];
}

static void open_pause(void) {
  game_keys = 1;
  remap = REMAP_OFF;
  layout = PAUSE;
  key_row = key_col = 0;
  if (speed_pid != focus_pid)
    speed_steps = 0;
  speed_pid = focus_pid;
  open_overlay(KEYS);
  if (kill(focus_pid, SIGTSTP) == 0)
    paused_pid = focus_pid;
}

static void state_time(struct timespec *t) {
  struct stat st;
  memset(t, 0, sizeof *t);
  if (stat(state_path, &st) == 0)
    *t = st.st_mtim;
}

static void state_save(void) {
  int pid = paused_pid;
  state_time(&state_before);
  resume_game(SIGUSR1);
  close_overlay();
  saving_pid = pid;
  saving_until = now_ms() + 20000;
}

static void state_quit(void) {
  resume_game(SIGTERM);
  close_overlay();
}

static void speed_step(int dir) {
  if (paused_pid && kill(paused_pid, SIGRTMIN + (dir > 0)) == 0)
    speed_steps += dir;
  draw();
}

static void state_load(void) {
  if (access(state_path, R_OK) != 0)
    return;
  resume_game(SIGUSR2);
  close_overlay();
}

static void message(const char *text) {
  if (mode != IDLE)
    return;
  snprintf(hint_text[0], sizeof hint_text[0], "%s", text);
  hint_text[1][0] = '\0';
  open_hint(2000);
}

static void state_poll(void) {
  struct timespec t;
  if (!saving_pid)
    return;
  state_time(&t);
  int saved =
      t.tv_sec != state_before.tv_sec || t.tv_nsec != state_before.tv_nsec;
  if (!saved && now_ms() < saving_until && kill(saving_pid, 0) == 0)
    return;
  message(saved ? "Saved" : "Could not save");
  saving_pid = 0;
}

static void pick_setup(int i) {
  char path[512], cmd[256], label[64];
  if (picked_from < NLAYOUTS)
    layout = picked_from;
  else
    layout_load();
  if (!setups[i].keys) {
    remap_start();
    open_overlay(KEYS);
    return;
  }
  keydef k = {.code = PICK_SETUP + i};
  key_label(&k, label, sizeof label);
  int later = !i && focus_padkeys && is_dosbox(focus_pid);
  user_padkeys_path(path, sizeof path);
  if (pad_name[0])
    write_pad_keys(path, setups[i].keys);
  close_overlay();
  padkeys_release();
  load_pad_keys(focus_pid);
  if (later)
    snprintf(cmd, sizeof cmd,
             "exec tinyhat-notice 'The game gets a joystick the next time it "
             "starts' 5");
  else
    snprintf(cmd, sizeof cmd, "exec tinyhat-notice 'Keys: %s' 3", label);
  run_shell(cmd);
}

static void remap_done(int code) {
  char label[64] = "", cmd[256];
  if (code) {
    int shift = shift_latched;
    shift_latched = 0;
    code_label(code, label, sizeof label);
    shift_latched = shift;
    if (strpbrk(label, "'\\"))
      snprintf(label, sizeof label, "the key");
  }
  save_pad_key(code);
  if (code)
    snprintf(cmd, sizeof cmd, "exec tinyhat-notice '%s is now %s' 3",
             button_label(), label);
  else
    snprintf(cmd, sizeof cmd, "exec tinyhat-notice '%s has its default key' 3",
             button_label());
  close_overlay();
  remap = REMAP_OFF;
  padkeys_release();
  load_pad_keys(remap_pid);
  run_shell(cmd);
}

static void remap_start(void) {
  remap = REMAP_BUTTON;
  remap_pid = focus_pid;
  key_row = layouts[layout].n > 6 ? 3 : 2;
  key_col = 1;
}

static void remap_press(int b, int role) {
  if (remap == REMAP_BUTTON) {
    if (b < 0 || b >= SDL_GAMEPAD_BUTTON_COUNT)
      return;
    remap_button = b;
    remap_role = role;
    remap = REMAP_KEY;
    draw();
  } else if (role == RA) {
    close_overlay();
    remap = REMAP_OFF;
  } else if (role == RX) {
    remap_done(0);
  } else if (role == RB) {
    int code = key_at(key_row, key_col)->code;
    code = code == LATCH_CTRL  ? KEY_LEFTCTRL
           : code == LATCH_ALT ? KEY_LEFTALT
                               : code;
    if (code == ACT_LAYOUT)
      press_selected_key();
    else if (code > 0 && code < SYM(0))
      remap_done(code);
  }
}

static void padkey_up(int b);

static void padkeys_release(void) {
  for (int i = 0; i < PAD_KEYS; i++)
    if (padkey_sent[i])
      padkey_up(i);
  stick_key = 0;
}

static int padkey_holds(int code) {
  for (int i = 0; i < PAD_KEYS; i++)
    if (padkey_sent[i] &&
        ((padkey_sent[i] & 0xffff) == code || padkey_sent[i] >> 16 == code))
      return 1;
  return 0;
}

static void padkey_up(int b) {
  int code = padkey_sent[b], first = code & 0xffff, second = code >> 16;
  padkey_sent[b] = 0;
  if (second && !padkey_holds(second))
    send_key(second, 0);
  if (!padkey_holds(first))
    send_key(first, 0);
}

static void padkey_down(int b, int code) {
  int first = code & 0xffff, second = code >> 16;
  int held = padkey_holds(first), both = second && padkey_holds(second);
  padkey_sent[b] = code;
  if (!held)
    send_key(first, 1);
  if (second && !both)
    send_key(second, 1);
}

static int padkeys_active(void) { return mode == IDLE && focus_padkeys; }

static int pointer_allowed(void) {
  return mode == IDLE && !focus_padkeys && !app_owns_pad();
}

static int have_handheld(void) {
  for (int i = 0; i < npads; i++)
    if (pads[i].handheld)
      return 1;
  return 0;
}

static int stick_points(void) { return mode == IDLE && have_handheld(); }

static void read_focus(void) {
  int pid = 0, game = 0, fullscreen = -1;
  focus_menu = 0;
  FILE *f = fopen(focus_path, "r");
  if (f) {
    if (fscanf(f, "%d %d %d %d", &pid, &game, &fullscreen, &focus_menu) < 2)
      pid = game = 0;
    fclose(f);
  }
  if (!focus_menu)
    menu_stepped = 0;
  focus_handheld = fullscreen >= 0 && have_handheld();
  if (focus_handheld)
    game = pid && fullscreen;
  if (focus_handheld && pid && pid == focus_pid && game != focus_game &&
      !focus_padkeys && now_ms() < fullscreen_pressed + 1500) {
    fullscreen_pressed = 0;
    focus_game = game;
    pad_use_checked = 0;
    run_shell(app_owns_pad()
                  ? "exec tinyhat-notice 'The gamepad controls the game' 3"
                  : "exec tinyhat-notice 'The gamepad moves the pointer' 3");
  }
  if (pid != focus_pid) {
    control = now_ms() >= control_until ? KEEP
              : control == CLOSING      ? TAKEN
              : control == SWITCHING    ? SWITCHED
                                        : KEEP;
    pad_use_checked = 0;
    padkeys_release();
    load_pad_keys(pid);
  }
  int changed = pid != focus_pid;
  focus_pid = pid;
  focus_game = game;
  if (changed && !asking && (hint || paused_pid))
    close_overlay();
  if (changed && pid)
    show_hint();
  if (focus_game && mode != IDLE && !game_keys && !asking)
    close_overlay();
}

static int motion_wanted(void) {
  if (close_pid)
    return 1;
  int stick = fabsf(lx) > DEADZONE || fabsf(ly) > DEADZONE;
  if (stick && stick_points())
    return 1;
  if (padkeys_active())
    return 0;
  if (chord_role >= 0)
    return 1;
  int held = dpad[0] || dpad[1] || dpad[2] || dpad[3];
  if (mode == KEYS)
    return held || shoulder_down[0] || shoulder_down[1] || fabsf(lx) > 0.5f ||
           fabsf(ly) > 0.5f;
  if (mode == MENU)
    return 0;
  return held || stick || fabsf(ry) > DEADZONE;
}

static int need_polling(void) {
  for (int i = 0; i < npads; i++)
    if (pads[i].fd < 0)
      return 1;
  return 0;
}

static void rearm(void) {
  int ms = motion_wanted()      ? TICK_MS
           : hotplug_pumps > 0  ? 100
           : need_polling()     ? 33
           : hint || saving_pid ? 100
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
  zwlr_virtual_pointer_v1_axis_discrete(vpointer, (uint32_t)now_ms(),
                                        WL_POINTER_AXIS_VERTICAL_SCROLL,
                                        wl_fixed_from_int(15 * steps), steps);
  zwlr_virtual_pointer_v1_frame(vpointer);
}

static void shoulder(int i, int down);

static int shoulder_key(int i) {
  if (mode != IDLE)
    return 0;
  if (focus_menu)
    return i ? KEY_PAGEDOWN : KEY_PAGEUP;
  return extra_key[i ? SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER
                     : SDL_GAMEPAD_BUTTON_LEFT_SHOULDER];
}

static int trigger_key(int i) {
  if (mode != IDLE)
    return 0;
  if (focus_menu)
    return i ? KEY_DOWN : KEY_UP;
  return extra_key[i ? PAD_R2 : PAD_L2];
}

static void tick(void) {
  if (hint && now_ms() >= hint_until)
    close_overlay();
  state_poll();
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
    for (int i = 0; i < 2; i++)
      if (shoulder_down[i] && t >= shoulder_at[i]) {
        shoulder_at[i] = t + 40;
        set_opacity(opacity + (i ? 0.03 : -0.03));
      }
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
  int pad_moves = pointer_allowed();
  if (!vpointer || (!pad_moves && !stick_points()))
    return;
  double dx = (pad_moves ? dpad[3] - dpad[2] : 0) + shape(lx),
         dy = (pad_moves ? dpad[1] - dpad[0] : 0) + shape(ly);
  if (dx != 0 || dy != 0) {
    menu_stepped = 0;
    int slow = 0;
    for (int i = 0; pad_moves && i < 2; i++)
      if (shoulder_down[i])
        slow = shoulder_slow[i] = 1;
    speed_ramp = speed_ramp < 1 ? speed_ramp + TICK_MS / 700.0 : 1;
    double v = slow ? 0.5 + 1.5 * speed_ramp : 3 + 19 * speed_ramp * speed_ramp;
    zwlr_virtual_pointer_v1_motion(vpointer, (uint32_t)now_ms(),
                                   wl_fixed_from_double(dx * v),
                                   wl_fixed_from_double(dy * v));
    zwlr_virtual_pointer_v1_frame(vpointer);
  } else {
    speed_ramp = 0;
  }
  if (!pad_moves)
    return;
  uint64_t t = now_ms();
  for (int i = 0; i < 2; i++)
    if (shoulder_down[i] && !shoulder_slow[i] && !top_combo &&
        !shoulder_key(i) && t >= shoulder_at[i]) {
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
  if (mode == KEYS) {
    if (down && !shoulder_down[i]) {
      set_opacity(opacity + (i ? 0.1 : -0.1));
      shoulder_at[i] = now_ms() + 300;
      shoulder_slow[i] = 1;
    }
    shoulder_down[i] = down;
    return;
  }
  if (down && !shoulder_down[i]) {
    shoulder_slow[i] = 0;
    shoulder_at[i] = now_ms() + 350;
  } else if (!down && shoulder_down[i] && !shoulder_slow[i] && !top_many &&
             !shoulder_key(i) && now_ms() < shoulder_at[i] &&
             pointer_allowed() && vpointer) {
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

static void release_buttons(void) {
  if (left_down)
    pointer_button(BTN_LEFT, left_down = 0);
  if (right_down)
    pointer_button(BTN_RIGHT, right_down = 0);
  if (middle_down)
    pointer_button(BTN_MIDDLE, middle_down = 0);
  chord_role = -1;
  chord_used = 0;
}

static void take_control(void) {
  release_buttons();
  padkeys_release();
  memset(dpad, 0, sizeof dpad);
  memset(shoulder_down, 0, sizeof shoulder_down);
  lx = ly = rx = ry = 0;
  speed_ramp = scroll_acc = 0;
  pad_use_checked = 0;
  control = CLOSING;
  control_until = now_ms() + 5000;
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
  p->fd = p->sdl_fd = -1;
  p->handheld =
      SDL_GetGamepadVendor(gp) == 0x1209 && SDL_GetGamepadProduct(gp) == 0x3100;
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
  if (p->handheld)
    read_focus();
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
    release_buttons();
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
static void top_button(int i, int down);
static void top_done(void);

static int sdl_fd(const pad *p) {
  char link[64], target[64];
  DIR *d = opendir("/proc/self/fd");
  struct dirent *e;
  int fd = -1;
  while (d && p->path[0] && fd < 0 && (e = readdir(d))) {
    snprintf(link, sizeof link, "/proc/self/fd/%.20s", e->d_name);
    ssize_t n = readlink(link, target, sizeof target - 1);
    if (n <= 0)
      continue;
    target[n] = '\0';
    if (!strcmp(target, p->path) && atoi(e->d_name) != p->fd)
      fd = atoi(e->d_name);
  }
  if (d)
    closedir(d);
  return fd;
}

static int pad_neutral(const pad *p) {
  for (int b = 0; b < SDL_GAMEPAD_BUTTON_COUNT; b++)
    if (SDL_GetGamepadButton(p->gp, (SDL_GamepadButton)b))
      return 0;
  return 1;
}

static void pad_grab(void) {
  int want = mode != IDLE || focus_padkeys;
  for (int i = 0; i < npads; i++) {
    if (pads[i].grabbed == want || !pad_neutral(&pads[i]))
      continue;
    if (want)
      pads[i].sdl_fd = sdl_fd(&pads[i]);
    if (pads[i].sdl_fd >= 0 &&
        ioctl(pads[i].sdl_fd, EVIOCGRAB, (void *)(intptr_t)want) == 0)
      pads[i].grabbed = want;
  }
}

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

static int restart_combo(void) {
  if (!start_down || !back_down || !(top_held[0] || top_held[2]) ||
      !(top_held[1] || top_held[3]))
    return 0;
  if (!restarting) {
    restarting = combo = top_many = 1;
    release_buttons();
    padkeys_release();
    handheld_hotkey(KEY_LEFTCTRL, KEY_LEFTALT, KEY_BACKSPACE);
  }
  return 1;
}

static void button(pad *p, SDL_GamepadButton b, int down) {
  if (down)
    pad_used_at = now_ms();
  if (p->handheld && b == SDL_GAMEPAD_BUTTON_LEFT_STICK) {
    if (mode == IDLE || !down) {
      if (down != left_down)
        pointer_button(BTN_LEFT, left_down = down);
      return;
    }
    if (mode == KEYS && remap)
      return;
    b = p->role[RB];
  }
  if (b == SDL_GAMEPAD_BUTTON_LEFT_SHOULDER ||
      b == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER)
    top_button(b == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, down);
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
    top_done();
    break;
  case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER:
    shoulder(1, down);
    top_done();
    break;
  default:
    break;
  }
  if (p->handheld && b == SDL_GAMEPAD_BUTTON_MISC1) {
    if (down) {
      fullscreen_pressed = now_ms();
      handheld_hotkey(KEY_LEFTALT, KEY_LEFTSHIFT, KEY_F);
    }
    return;
  }
  if (down && restart_combo())
    return;
  if (down && start_down && back_down) {
    combo = 1;
    release_buttons();
    if (mode == KEYS)
      close_overlay();
    else if (has_state(focus_pid))
      open_pause();
    else
      open_keys(focus_game);
    return;
  }
  if (combo) {
    if (!start_down && !back_down)
      combo = restarting = 0;
    return;
  }
  int role = role_of(p, b);
  if (b >= 0 && b < SDL_GAMEPAD_BUTTON_COUNT && !down && padkey_sent[b]) {
    padkey_up(b);
    return;
  }
  int extra = b < 0 || b >= SDL_GAMEPAD_BUTTON_COUNT ? 0
              : role >= 0 && extra_role[role]        ? extra_role[role]
                                                     : extra_key[b];
  if (focus_menu && (b == SDL_GAMEPAD_BUTTON_LEFT_SHOULDER ||
                     b == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER))
    extra = shoulder_key(b == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER);
  if (focus_menu && role == RB && menu_stepped)
    extra = KEY_ENTER;
  if (down && mode == IDLE && extra == KEY_KEYBOARD) {
    open_keys(0);
    return;
  }
  if (down && mode == IDLE && extra) {
    menu_stepped = focus_menu;
    padkey_down(b, extra);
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
               : role == RA                         ? KEY_SPACE
               : role == RY                         ? KEY_TAB
               : role == RX                         ? KEY_F10
                                                    : 0;
    if (code)
      padkey_down(b, code);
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
      if (it.act == WIN_CLOSE && game_keys) {
        close_game();
      } else if (it.act) {
        if (it.act == WIN_CLOSE)
          take_control();
        wl_display_roundtrip(dpy);
        window_action(it.act);
        wl_display_flush(dpy);
      } else
        launch(it.exec);
    } else if (role == RA && game_keys) {
      close_overlay();
    } else if (role == RX && window_menu) {
      close_overlay();
    } else if (role == RA && window_menu) {
      load_items();
      menu_sel = -1;
      draw();
    } else if (role == RX)
      open_window_menu();
    else if (role == RA)
      close_overlay();
    else if (role == RY && !window_menu)
      open_keys(0);
    return;
  }
  if (asking) {
    ask_button(b, role);
    return;
  }
  if (mode == KEYS && layout >= NLAYOUTS) {
    if (role == RB || b == SDL_GAMEPAD_BUTTON_START)
      press_selected_key();
    else if (role == RA && layout == PAUSE)
      close_overlay();
    else if (role == RA && picked_from == PAUSE)
      open_pause();
    else if (role == RA)
      pick_layout(picked_from);
    else if (role == RY)
      close_overlay();
    return;
  }
  if (mode == KEYS && remap) {
    remap_press(b, role);
    return;
  }
  if (mode == KEYS) {
    if (role == RB)
      press_selected_key();
    else if (role == RA)
      tap_key(KEY_BACKSPACE, 0);
    else if (role == RX)
      tap_key(KEY_SPACE, 0);
    else if (role == RY)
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
  if (role == RX) {
    game_keys = 0;
    load_items();
    menu_sel = -1;
    open_overlay(MENU);
  } else if (role == RY) {
    open_keys(0);
  }
}

static int dpad_key(SDL_GamepadButton b, int code) {
  return extra_key[b] ? extra_key[b] : code;
}

static void top_esc_release(void) {
  if (top_esc)
    send_key(KEY_ESC, top_esc = 0);
}

static void top_button(int i, int down) {
  top_held[i] = down;
  int n = top_held[0] + top_held[1] + top_held[2] + top_held[3];
  if (n > 1)
    top_many = 1;
  if (n == 4 && !top_combo) {
    top_combo = 1;
    if (mode == MENU || (mode == KEYS && layout >= NLAYOUTS))
      close_overlay();
    else {
      padkeys_release();
      send_key(KEY_ESC, top_esc = 1);
    }
  }
  if (n < 4)
    top_esc_release();
}

static void top_done(void) {
  if (!top_held[0] && !top_held[1] && !top_held[2] && !top_held[3])
    top_many = top_combo = 0;
}

static void axis(pad *p, SDL_GamepadAxis a, Sint16 value) {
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
  case SDL_GAMEPAD_AXIS_LEFT_TRIGGER:
  case SDL_GAMEPAD_AXIS_RIGHT_TRIGGER: {
    int i = a == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, down = v > 0.5f;
    int b = i ? PAD_R2 : PAD_L2;
    if (down != p->trigger[i])
      top_button(2 + i, down);
    if (down && !p->trigger[i] && restart_combo()) {
      p->trigger[i] = down;
      return;
    }
    if (!down && padkey_sent[b]) {
      padkey_up(b);
    } else if (down && !p->trigger[i] && trigger_key(i)) {
      menu_stepped = focus_menu;
      padkey_down(b, trigger_key(i));
    } else if (p->handheld && !down && p->trigger[i] && !top_many) {
      take_control();
      control = SWITCHING;
      handheld_hotkey(KEY_LEFTALT, i ? 0 : KEY_LEFTSHIFT, KEY_TAB);
    }
    p->trigger[i] = down;
    top_done();
    return;
  }
  default:
    return;
  }
  if (mode == MENU &&
      (a == SDL_GAMEPAD_AXIS_LEFTX || a == SDL_GAMEPAD_AXIS_LEFTY))
    menu_aim(lx, ly);
  if (a == SDL_GAMEPAD_AXIS_LEFTX || a == SDL_GAMEPAD_AXIS_LEFTY) {
    int code = !padkeys_active() || p->handheld ? 0
               : ly < -0.5f ? dpad_key(SDL_GAMEPAD_BUTTON_DPAD_UP, KEY_UP)
               : ly > 0.5f  ? dpad_key(SDL_GAMEPAD_BUTTON_DPAD_DOWN, KEY_DOWN)
               : lx < -0.5f ? dpad_key(SDL_GAMEPAD_BUTTON_DPAD_LEFT, KEY_LEFT)
               : lx > 0.5f  ? dpad_key(SDL_GAMEPAD_BUTTON_DPAD_RIGHT, KEY_RIGHT)
                            : 0;
    if (code != stick_key) {
      if (padkey_sent[PAD_STICK])
        padkey_up(PAD_STICK);
      if (code)
        padkey_down(PAD_STICK, code);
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
    case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
      pad *p = find_pad(e.gaxis.which);
      if (p)
        axis(p, (SDL_GamepadAxis)e.gaxis.axis, e.gaxis.value);
      break;
    }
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

static void bar_to_pointer(void) {
  double top = PAD_EDGE + 16 * zoom, h = surf_h - 2 * top;
  set_opacity(1 - 0.85 * (pointer_y - top - THUMB_H / 2.0) / (h - THUMB_H));
}

static void pointer_enter(void *data, struct wl_pointer *ptr, uint32_t serial,
                          struct wl_surface *s, wl_fixed_t x, wl_fixed_t y) {
  (void)data;
  (void)ptr;
  (void)serial;
  (void)s;
  pointer_x = wl_fixed_to_double(x);
  pointer_y = wl_fixed_to_double(y);
}

static void pointer_leave(void *data, struct wl_pointer *ptr, uint32_t serial,
                          struct wl_surface *s) {
  (void)data;
  (void)ptr;
  (void)serial;
  (void)s;
  bar_drag = 0;
}

static void pointer_motion(void *data, struct wl_pointer *ptr, uint32_t time,
                           wl_fixed_t x, wl_fixed_t y) {
  (void)data;
  (void)ptr;
  (void)time;
  pointer_x = wl_fixed_to_double(x);
  pointer_y = wl_fixed_to_double(y);
  if (bar_drag && mode == KEYS)
    bar_to_pointer();
}

static void pointer_press(void *data, struct wl_pointer *ptr, uint32_t serial,
                          uint32_t time, uint32_t button, uint32_t state) {
  (void)data;
  (void)ptr;
  (void)serial;
  (void)time;
  if (button != BTN_LEFT)
    return;
  bar_drag = state == WL_POINTER_BUTTON_STATE_PRESSED && mode == KEYS &&
             has_bar() && pointer_x >= surf_w - BAR_W - 6;
  if (bar_drag)
    bar_to_pointer();
}

static void pointer_axis(void *data, struct wl_pointer *ptr, uint32_t time,
                         uint32_t axis, wl_fixed_t value) {
  (void)data;
  (void)ptr;
  (void)time;
  if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL && mode == KEYS)
    set_opacity(opacity - wl_fixed_to_double(value) / 300);
}

static const struct wl_pointer_listener pointer_listener = {
    .enter = pointer_enter,
    .leave = pointer_leave,
    .motion = pointer_motion,
    .button = pointer_press,
    .axis = pointer_axis,
};

static void seat_capabilities(void *data, struct wl_seat *st, uint32_t caps) {
  static struct wl_pointer *ptr;
  (void)data;
  if (caps & WL_SEAT_CAPABILITY_POINTER && !ptr) {
    ptr = wl_seat_get_pointer(st);
    wl_pointer_add_listener(ptr, &pointer_listener, NULL);
  } else if (!(caps & WL_SEAT_CAPABILITY_POINTER) && ptr) {
    wl_pointer_destroy(ptr);
    ptr = NULL;
  }
}

static const struct wl_seat_listener seat_listener = {.capabilities =
                                                          seat_capabilities};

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
        hotplug_pumps = 20;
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
  int password = argc > 2 && argc < 5 && !strcmp(argv[1], "--password"),
      min = argc > 3 ? atoi(argv[3]) : 0;
  if (argc > 1 && !password && (argc > 2 || strcmp(argv[1], "--used"))) {
    fprintf(stderr, "usage: %s [--used | --password PROMPT [MINIMUM]]\n",
            argv[0]);
    return 2;
  }
  const char *rt = getenv("XDG_RUNTIME_DIR");
  if (!rt || !*rt) {
    fprintf(stderr, "tinyhat-onscreen: XDG_RUNTIME_DIR is not set\n");
    return 1;
  }
  if (argc > 1)
    return ask_running(password ? argv[2] : NULL, min < 0    ? 0
                                                  : min > 20 ? 20
                                                             : min);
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
  wl_seat_add_listener(seat, &seat_listener, NULL);
  opacity_load();
  xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
  keymap_load();
  vpointer =
      zwlr_virtual_pointer_manager_v1_create_virtual_pointer(pointer_mgr, seat);
  setup_keyboard();
  snprintf(focus_path, sizeof focus_path, "%s/tinyhat-focus", rt);
  read_focus();
  SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
  SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
  SDL_SetHint(SDL_HINT_APP_NAME, "Tiny Hat on-screen controls");
  if (!SDL_Init(SDL_INIT_GAMEPAD)) {
    fprintf(stderr, "tinyhat-onscreen: %s\n", SDL_GetError());
    return 1;
  }
  timer_fd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
  notify_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
  inotify_add_watch(notify_fd, "/dev/input", IN_CREATE | IN_DELETE | IN_ATTRIB);
  runtime_wd = inotify_add_watch(notify_fd, rt, IN_MOVED_TO | IN_CLOSE_WRITE);
  atexit(resume_at_exit);
  ask_listen();
  hotplug_pumps = 50;
  pump();
  keypad_scan();
  rearm();
  for (;;) {
    struct pollfd fds[5 + 2 * MAXPADS];
    int nfds = 0;
    fds[nfds++] =
        (struct pollfd){.fd = wl_display_get_fd(dpy), .events = POLLIN};
    fds[nfds++] = (struct pollfd){.fd = timer_fd, .events = POLLIN};
    fds[nfds++] = (struct pollfd){.fd = notify_fd, .events = POLLIN};
    for (int i = 0; i < npads; i++)
      if (pads[i].fd >= 0)
        fds[nfds++] =
            (struct pollfd){.fd = pads[i].grabbed ? pads[i].sdl_fd : pads[i].fd,
                            .events = POLLIN};
    int keyfds = nfds;
    for (int i = 0; i < nkeypads; i++)
      fds[nfds++] = (struct pollfd){.fd = keypads[i].fd, .events = POLLIN};
    int padfds = nfds;
    fds[nfds++] = (struct pollfd){.fd = listen_fd, .events = POLLIN};
    fds[nfds++] = (struct pollfd){.fd = ask_fd, .events = POLLIN};
    while (wl_display_prepare_read(dpy) != 0)
      if (wl_display_dispatch_pending(dpy) < 0) {
        SDL_Quit();
        return 1;
      }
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
    if (fds[padfds + 1].revents)
      close_overlay();
    if (fds[padfds].revents & POLLIN)
      ask_accept();
    for (int i = padfds - 1; i >= keyfds; i--)
      if (fds[i].revents & (POLLIN | POLLERR | POLLHUP)) {
        keypad_read(i - keyfds);
        activity = 1;
      }
    for (int i = 3; i < keyfds; i++)
      if (fds[i].revents & (POLLIN | POLLERR | POLLHUP)) {
        char drain[1024];
        int own = 1;
        for (int j = 0; j < npads; j++)
          own &= !pads[j].grabbed || pads[j].sdl_fd != fds[i].fd;
        while (own && read(fds[i].fd, drain, sizeof drain) > 0)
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
    pad_grab();
    rearm();
  }
  SDL_Quit();
  return 0;
}
