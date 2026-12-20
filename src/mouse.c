/* mouse.c - clicks on chrome, divider dragging, and mouse reporting to programs
 * that ask for it (hold Shift to select anyway). What a click does to a
 * terminal is in pointer.h and urls.h. */
#include "mouse.h"
#include "app.h"
#include "boardwin.h"
#include "input.h"
#include "modes.h"
#include "pointer.h"
#include "render.h"
#include "urls.h"
#include <windowsx.h>
#include <shellapi.h>
#include <stdlib.h>

static GhosttyMouseEncoder encoder;
static GhosttyMouseEvent event;

typedef enum { DRAG_NONE, DRAG_SELECT, DRAG_DIVIDER, DRAG_REPORT } Drag;
static Drag drag;
static int drag_pane, drag_node;
static int drag_tab, drag_panes;       /* what drag_node is an index into */
static GhosttyTerminalScreen drag_screen; /* where the selection began */
static Buttons down; /* invariant: drag == DRAG_REPORT iff down.held */
static int reported_pane;              /* whose motion the encoder remembers */
static POINT last_pos;
static Clicks clicks;
static int wheel_acc;

bool mouse_init(void) {
  bool per_cell = true; /* motion is news only when it reaches another cell */
  return ghostty_mouse_encoder_new(NULL, &encoder) == GHOSTTY_SUCCESS &&
         ghostty_mouse_event_new(NULL, &event) == GHOSTTY_SUCCESS &&
         ghostty_mouse_encoder_set(encoder, GHOSTTY_MOUSE_ENCODER_OPT_TRACK_LAST_CELL, &per_cell) == GHOSTTY_SUCCESS;
}

static Pane *pane_at(int x, int y) {
  Tab *t = cur_tab();
  if (t->zoomed) {
    Pane *p = focused_pane();
    Box a = app_pane_area();
    return x >= a.x && x < a.x + a.w && y >= a.y && y < a.y + a.h ? p : NULL;
  }
  int ids[LAYOUT_MAX_PANES];
  int n = layout_panes(&t->layout, ids, LAYOUT_MAX_PANES);
  for (int i = 0; i < n; i++) {
    Pane *p = pane_by_id(ids[i]);
    if (p && x >= p->box.x && x < p->box.x + p->box.w && y >= p->box.y && y < p->box.y + p->box.h) return p;
  }
  return NULL;
}

static bool tracking(Pane *p) {
  bool on = false;
  pane_lock(p);
  ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_MOUSE_TRACKING, &on);
  pane_unlock(p);
  return on && !(GetKeyState(VK_SHIFT) < 0) && !p->exited;
}

static void report(Pane *p, GhosttyMouseAction action, GhosttyMouseButton button, int x, int y, bool pressed) {
  if (p->id != reported_pane) ghostty_mouse_encoder_reset(encoder);
  reported_pane = p->id;
  GhosttyMouseEncoderSize size = GHOSTTY_INIT_SIZED(GhosttyMouseEncoderSize);
  size.screen_width = (uint32_t)(p->cols * app.cell_w);
  size.screen_height = (uint32_t)(p->rows * app.cell_h);
  size.cell_width = (uint32_t)app.cell_w;
  size.cell_height = (uint32_t)app.cell_h;
  GhosttyMousePosition pos = { (float)(x - p->grid.x), (float)(y - p->grid.y) };

  ghostty_mouse_event_set_action(event, action);
  if (button == GHOSTTY_MOUSE_BUTTON_UNKNOWN) ghostty_mouse_event_clear_button(event);
  else ghostty_mouse_event_set_button(event, button);
  ghostty_mouse_event_set_mods(event, input_mods());
  ghostty_mouse_event_set_position(event, pos);

  uint8_t out[64];
  size_t written = 0;
  pane_lock(p);
  ghostty_mouse_encoder_set_from_terminal(encoder, p->term);
  ghostty_mouse_encoder_set(encoder, GHOSTTY_MOUSE_ENCODER_OPT_SIZE, &size);
  ghostty_mouse_encoder_set(encoder, GHOSTTY_MOUSE_ENCODER_OPT_ANY_BUTTON_PRESSED, &pressed);
  GhosttyResult r = ghostty_mouse_encoder_encode(encoder, event, out, sizeof out, &written);
  pane_unlock(p);
  if (r == GHOSTTY_SUCCESS && written && written <= sizeof out) pane_write(p, out, written);
}

/* Viewport cell under a pixel, clamped into the grid. */
static GhosttyPoint cell_at(const Pane *p, int x, int y) {
  return pointer_cell(p->grid, app.cell_w, app.cell_h, p->cols, p->rows, x, y);
}

static void select_start(Pane *p, int x, int y, int count) {
  GhosttyPoint pt = cell_at(p, x, y);
  pane_lock(p);
  select_begin(p->term, pt, count, &p->anchor, &drag_screen);
  pane_unlock(p);
}

static void select_to(Pane *p, int x, int y) {
  GhosttyPoint pt = cell_at(p, x, y);
  bool block = GetKeyState(VK_MENU) < 0;
  pane_lock(p);
  select_extend(p->term, pt, block, &p->anchor, drag_screen);
  pane_unlock(p);
}

static void scroll(Pane *p, intptr_t rows) {
  GhosttyTerminalScrollViewport v = { .tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_DELTA };
  v.value.delta = rows;
  pane_lock(p);
  ghostty_terminal_scroll_viewport(p->term, v);
  pane_unlock(p);
}

/* A program that follows the mouse gets the middle click itself, unless Shift is
 * held. Pane lock held. */
static bool clicks_are_ours(Pane *p) {
  bool on = false;
  pane_assert_locked(p);
  ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_MOUSE_TRACKING, &on);
  return !on || GetKeyState(VK_SHIFT) < 0 || p->exited;
}

static bool over_grid(const Pane *p, int x, int y) {
  return x >= p->grid.x && y >= p->grid.y && x < p->grid.x + p->cols * app.cell_w &&
         y < p->grid.y + p->rows * app.cell_h;
}

/* Underlines the address under the mouse. */
int mouse_link_spans(Pane *p, Span *out, int cap) {
  static wchar_t url[URL_UNITS];
  int n = 0;
  if (!app.set.plain_links || app.palette.open ||
      !over_grid(p, app.hover.x, app.hover.y) || !clicks_are_ours(p))
    return 0;
  GhosttyPoint pt = cell_at(p, app.hover.x, app.hover.y);
  url_written(p->term, pt.value.coordinate.x, (int)pt.value.coordinate.y, url, out, cap, &n);
  return n;
}

bool mouse_over_link(int x, int y) {
  Pane *p = app.ntabs && !app.palette.open ? pane_at(x, y) : NULL;
  if (!p || !over_grid(p, x, y)) return false;
  GhosttyPoint pt = cell_at(p, x, y);
  pane_lock(p);
  bool yes = clicks_are_ours(p) && url_under(p->term, pt, app.set.plain_links);
  pane_unlock(p);
  return yes;
}

static wchar_t last_url[URL_UNITS];

const wchar_t *mouse_last_url(void) { return last_url; }

/* Middle click on a link. False: there was none. */
static bool open_link(Pane *p, int x, int y) {
  static wchar_t url[URL_UNITS];
  if (!over_grid(p, x, y)) return false; /* cell_at would pick the nearest cell */
  GhosttyPoint pt = cell_at(p, x, y);
  pane_lock(p);
  UrlDo what = url_click(p->term, pt, app.set.plain_links, url);
  pane_unlock(p);
  if (what == URL_NONE) return false;
  if (what == URL_REFUSED) {
    app_toast(L"Only http and https links are opened");
    return true;
  }
  wcscpy_s(last_url, URL_UNITS, url);
  if (!app.scripted) ShellExecuteW(app.hwnd, L"open", url, NULL, NULL, SW_SHOWNORMAL);
  return true;
}

static bool has_selection(Pane *p) {
  pane_lock(p);
  bool has = select_any(p->term);
  pane_unlock(p);
  return has;
}

static void focus_pane(Pane *p) {
  if (cur_tab()->focus == p->id) return;
  cur_tab()->focus = p->id;
  focushist_visit(&app.focus_hist, p->id);
  pane_lock(p);
  status_seen(&p->meta.status);
  pane_unlock(p);
  app_redraw();
}

static void context_menu(Pane *p, int x, int y) {
  HMENU menu = CreatePopupMenu();
  if (!menu) return;
  AppendMenuW(menu, MF_STRING, ACT_COPY, L"Copy");
  AppendMenuW(menu, MF_STRING, ACT_PASTE, L"Paste");
  AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
  AppendMenuW(menu, MF_STRING, ACT_SPLIT_RIGHT, L"Split right");
  AppendMenuW(menu, MF_STRING, ACT_SPLIT_DOWN, L"Split down");
  AppendMenuW(menu, MF_STRING, ACT_NEW_TAB, L"New tab");
  AppendMenuW(menu, MF_STRING, ACT_CLOSE_PANE, L"Close pane");
  AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
  AppendMenuW(menu, MF_STRING, ACT_PALETTE, L"Settings and commands...");
  focus_pane(p);
  POINT pt = { x, y };
  ClientToScreen(app.hwnd, &pt);
  int cmd = (int)TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, app.hwnd, NULL);
  DestroyMenu(menu);
  if (cmd) action_run((Action)cmd);
}

#define DROP_MAX 64

/* Files dragged onto the window go to the pane they were dropped on. */
static void dropped(HDROP drop) {
  static wchar_t path[DROP_MAX][MAX_PATH];
  const wchar_t *paths[DROP_MAX];
  UINT count = DragQueryFileW(drop, 0xFFFFFFFF, NULL, 0);
  int n = 0;
  for (UINT i = 0; i < count && n < DROP_MAX; i++) {
    UINT len = DragQueryFileW(drop, i, NULL, 0);
    if (!len || len >= MAX_PATH || !DragQueryFileW(drop, i, path[n], MAX_PATH)) continue;
    paths[n] = path[n];
    n++;
  }
  POINT at_point = { 0 };
  DragQueryPoint(drop, &at_point);
  DragFinish(drop);
  Pane *p = pane_at(at_point.x, at_point.y);
  if (!p) p = focused_pane();
  if (!p || !n) return;
  if (app.palette.open) palette_close();
  copy_end(false);
  find_close();
  focus_pane(p);
  app.keys.window_pending = false;
  input_insert_paths(p, paths, n);
  if (!app.scripted) SetForegroundWindow(app.hwnd); /* the next key belongs here */
  app_redraw();
}

static void button_down(HWND h, GhosttyMouseButton button, int x, int y) {
  last_pos.x = x;
  last_pos.y = y;
  app.keys.window_pending = false; /* never send a held key to another pane */
  if (drag == DRAG_REPORT) { /* another button while one is down */
    Pane *p = pane_by_id(drag_pane);
    buttons_press(&down, button);
    if (p) report(p, GHOSTTY_MOUSE_ACTION_PRESS, button, x, y, true);
    return;
  }
  if (app.palette.open && app.palette.tasks) {
    if (tasks_down(x, y, button != GHOSTTY_MOUSE_BUTTON_LEFT)) return;
  } else if (app.palette.open) {
    palette_click(x, y, button == GHOSTTY_MOUSE_BUTTON_RIGHT);
    return;
  }
  if (button == GHOSTTY_MOUSE_BUTTON_LEFT && render_settings_hint_at(x, y)) {
    action_run(ACT_PALETTE);
    return;
  }
  int tab = render_tab_at(x, y);
  if (tab >= 0) {
    if (tab == app.ntabs) action_run(ACT_NEW_TAB);
    else if (button == GHOSTTY_MOUSE_BUTTON_MIDDLE ||
             (button == GHOSTTY_MOUSE_BUTTON_LEFT && render_tab_close_at(x, y) == tab))
      app_close_tab(tab);
    else {
      app.cur = tab;
      app_relayout();
      if (button == GHOSTTY_MOUSE_BUTTON_LEFT &&
          pointer_click(&clicks, x, y, GetTickCount64(), GetDoubleClickTime(), app.cell_w, app.cell_h) == 2)
        action_run(ACT_RENAME_TAB);
    }
    app_redraw();
    return;
  }
  if (button == GHOSTTY_MOUSE_BUTTON_LEFT && !cur_tab()->zoomed) {
    int node = layout_divider_at(&cur_tab()->layout, x, y, app_scale(3));
    if (node >= 0) {
      drag = DRAG_DIVIDER;
      drag_node = node;
      drag_tab = app.cur;
      drag_panes = layout_count(&cur_tab()->layout);
      SetCapture(h);
      return;
    }
  }
  Pane *p = pane_at(x, y);
  if (!p) return;
  bool was_focused = cur_tab()->focus == p->id;
  focus_pane(p);
  bool theirs = tracking(p);
  /* opening a link leaves selection, search and copy mode as they are */
  if (button == GHOSTTY_MOUSE_BUTTON_MIDDLE && !theirs && open_link(p, x, y)) return;
  copy_end(false); /* otherwise the mouse takes over from the keyboard modes */
  find_close();

  if (theirs) {
    drag = DRAG_REPORT;
    drag_pane = p->id;
    down = (Buttons){ 0 };
    buttons_press(&down, button);
    SetCapture(h);
    report(p, GHOSTTY_MOUSE_ACTION_PRESS, button, x, y, true);
    return;
  }
  if (button == GHOSTTY_MOUSE_BUTTON_LEFT) {
    select_start(p, x, y, pointer_click(&clicks, x, y, GetTickCount64(), GetDoubleClickTime(),
                                        app.cell_w, app.cell_h));
    drag = DRAG_SELECT;
    drag_pane = p->id;
    SetCapture(h);
    app_redraw();
  } else if (button == GHOSTTY_MOUSE_BUTTON_RIGHT) {
    if (app.set.right_click == RCLICK_MENU) { context_menu(p, x, y); return; }
    if (app.set.right_click == RCLICK_COPY_PASTE) {
      if (has_selection(p)) {
        input_copy(p);
        pane_lock(p);
        ghostty_terminal_set(p->term, GHOSTTY_TERMINAL_OPT_SELECTION, NULL);
        pane_unlock(p);
        app_redraw();
        return;
      }
    }
    if (was_focused) input_paste(p);
  } else if (button == GHOSTTY_MOUSE_BUTTON_MIDDLE) {
    input_paste(p);
  }
}

static void button_up(GhosttyMouseButton button, int x, int y) {
  Drag d = drag;
  last_pos.x = x;
  last_pos.y = y;
  if (app.palette.open && app.palette.tasks) {
    if (button == GHOSTTY_MOUSE_BUTTON_LEFT) tasks_up(x, y);
    return;
  }
  if (d == DRAG_NONE) return;
  Pane *p = pane_by_id(drag_pane);
  if (d == DRAG_REPORT) {
    if (!buttons_release(&down, button)) return;
    if (p) report(p, GHOSTTY_MOUSE_ACTION_RELEASE, button, x, y, down.held != 0);
    if (down.held) return; /* motion carries on with a button that is still down */
  }
  drag = DRAG_NONE; /* before ReleaseCapture, which reports the capture as lost */
  ReleaseCapture();
  if (d == DRAG_SELECT && p && app.set.copy_on_select && has_selection(p)) input_copy(p);
}

/* Something else took the mouse (Alt+Tab, a dialog): the releases will never
 * arrive, so send them, or the program thinks the buttons are still down. */
void mouse_end_drag(void) {
  Pane *p = drag == DRAG_REPORT ? pane_by_id(drag_pane) : NULL;
  GhosttyMouseButton button;
  while (p && buttons_drop(&down, &button))
    report(p, GHOSTTY_MOUSE_ACTION_RELEASE, button, last_pos.x, last_pos.y, down.held != 0);
  down = (Buttons){ 0 };
  drag = DRAG_NONE;
}

static void capture_lost(void) {
  Pane *p = drag == DRAG_REPORT ? pane_by_id(drag_pane) : NULL;
  GhosttyMouseButton button;
  while (p && buttons_drop(&down, &button))
    report(p, GHOSTTY_MOUSE_ACTION_RELEASE, button, last_pos.x, last_pos.y, down.held != 0);
  down = (Buttons){ 0 };
  drag = DRAG_NONE;
  if (app.palette.open && app.palette.tasks) tasks_cancel_drag();
}

/* Redraws when the mouse moves onto or off something that lights up. */
static void hover(int x, int y) {
  static bool on_link;
  int before = render_hover_at(app.hover.x, app.hover.y);
  app.hover.x = x;
  app.hover.y = y;
  bool link = mouse_over_link(x, y);
  /* on a link every move redraws: the underline follows from one to the next */
  if (link || on_link || render_hover_at(x, y) != before) app_redraw();
  on_link = link;
}

static void moved(int x, int y) {
  last_pos.x = x;
  last_pos.y = y;
  if (app.palette.open && app.palette.tasks) {
    app.hover.x = x;
    app.hover.y = y;
    tasks_move(x, y);
    return;
  }
  if (app.palette.open) return;
  hover(x, y);
  if (drag == DRAG_DIVIDER) {
    /* another tab, or a pane came or went: the node index means something else */
    if (app.cur != drag_tab || layout_count(&cur_tab()->layout) != drag_panes) return;
    layout_drag_divider(&cur_tab()->layout, drag_node, x, y);
    app_relayout();
    app_redraw();
    return;
  }
  Pane *p = drag != DRAG_NONE ? pane_by_id(drag_pane) : pane_at(x, y);
  if (!p) return;
  if (drag == DRAG_SELECT) {
    select_to(p, x, y);
    app_redraw();
  } else if (drag == DRAG_REPORT) {
    report(p, GHOSTTY_MOUSE_ACTION_MOTION, down.motion, x, y, true);
  } else {
    if (app.set.focus_mouse) focus_pane(p);
    if (cur_tab()->focus == p->id && tracking(p))
      report(p, GHOSTTY_MOUSE_ACTION_MOTION, GHOSTTY_MOUSE_BUTTON_UNKNOWN, x, y, false);
  }
}

static void wheel(HWND h, WPARAM wp, LPARAM lp) {
  POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
  ScreenToClient(h, &pt);
  wheel_acc += GET_WHEEL_DELTA_WPARAM(wp);
  int notches = wheel_acc / WHEEL_DELTA;
  wheel_acc -= notches * WHEEL_DELTA;
  if (!notches) return;
  if (app.palette.open && app.palette.tasks) { tasks_wheel(notches > 0 ? -1 : 1); return; }
  if (app.palette.open) { palette_wheel(notches > 0 ? -1 : 1); return; }
  if (GetKeyState(VK_CONTROL) < 0) {
    action_run(notches > 0 ? ACT_FONT_BIGGER : ACT_FONT_SMALLER);
    return;
  }
  Pane *p = pane_at(pt.x, pt.y);
  if (!p) return;
  if (tracking(p)) {
    for (int i = 0; i < abs(notches) && i < 10; i++)
      report(p, GHOSTTY_MOUSE_ACTION_PRESS,
             notches > 0 ? GHOSTTY_MOUSE_BUTTON_FOUR : GHOSTTY_MOUSE_BUTTON_FIVE, pt.x, pt.y, false);
    return;
  }
  pane_lock(p);
  Wheel w = pointer_wheel(p->term, notches, app.set.scroll_lines);
  pane_unlock(p);
  if (w.what == WHEEL_ARROWS) {
    for (int i = 0; i < w.lines; i++) pane_write(p, w.arrow, 3);
  } else if (w.what == WHEEL_SCROLL) {
    scroll(p, w.lines);
    if (drag == DRAG_SELECT && p->id == drag_pane) select_to(p, pt.x, pt.y);
    app_redraw();
  }
}

void mouse_tick(void) {
  /* dragging a selection above or below the pane keeps scrolling */
  if (drag != DRAG_SELECT) return;
  Pane *p = pane_by_id(drag_pane);
  if (!p) return;
  int dir = last_pos.y < p->grid.y ? -1 : last_pos.y >= p->grid.y + p->grid.h ? 1 : 0;
  if (!dir) return;
  scroll(p, dir);
  select_to(p, last_pos.x, last_pos.y);
  app_redraw();
}

bool mouse_message(HWND h, UINT m, WPARAM wp, LPARAM lp) {
  int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
  switch (m) {
    case WM_LBUTTONDOWN: button_down(h, GHOSTTY_MOUSE_BUTTON_LEFT, x, y); return true;
    case WM_MBUTTONDOWN: button_down(h, GHOSTTY_MOUSE_BUTTON_MIDDLE, x, y); return true;
    case WM_RBUTTONDOWN: button_down(h, GHOSTTY_MOUSE_BUTTON_RIGHT, x, y); return true;
    case WM_LBUTTONUP: button_up(GHOSTTY_MOUSE_BUTTON_LEFT, x, y); return true;
    case WM_MBUTTONUP: button_up(GHOSTTY_MOUSE_BUTTON_MIDDLE, x, y); return true;
    case WM_RBUTTONUP: button_up(GHOSTTY_MOUSE_BUTTON_RIGHT, x, y); return true;
    case WM_MOUSEMOVE: {
      TRACKMOUSEEVENT leave = { sizeof leave, TME_LEAVE, h, 0 };
      TrackMouseEvent(&leave);
      moved(x, y);
      return true;
    }
    case WM_MOUSELEAVE: hover(-1, -1); return true;
    case WM_MOUSEWHEEL: wheel(h, wp, lp); return true;
    case WM_DROPFILES: dropped((HDROP)wp); return true;
    case WM_CAPTURECHANGED: capture_lost(); return true;
    default: return false;
  }
}
