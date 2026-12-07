/* mouse.c - clicks on chrome, divider dragging, selection, wheel, and mouse
 * reporting to programs that ask for it (hold Shift to select anyway). */
#include "berth.h"
#include <windowsx.h>
#include <shellapi.h>
#include <stdlib.h>
#include <string.h>

static GhosttyMouseEncoder encoder;
static GhosttyMouseEvent event;

typedef enum { DRAG_NONE, DRAG_SELECT, DRAG_DIVIDER, DRAG_REPORT } Drag;
static Drag drag;
static int drag_pane, drag_node;
static GhosttyMouseButton drag_button;
static POINT last_pos;
static int clicks;
static ULONGLONG last_click;
static POINT last_click_pos;
static int wheel_acc;

bool mouse_init(void) {
  return ghostty_mouse_encoder_new(NULL, &encoder) == GHOSTTY_SUCCESS &&
         ghostty_mouse_event_new(NULL, &event) == GHOSTTY_SUCCESS;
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

static void report(Pane *p, GhosttyMouseAction action, GhosttyMouseButton button, int x, int y, bool held) {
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
  ghostty_mouse_encoder_set(encoder, GHOSTTY_MOUSE_ENCODER_OPT_ANY_BUTTON_PRESSED, &held);
  GhosttyResult r = ghostty_mouse_encoder_encode(encoder, event, out, sizeof out, &written);
  pane_unlock(p);
  if (r == GHOSTTY_SUCCESS && written && written <= sizeof out) pane_write(p, out, written);
}

/* Viewport cell under a pixel, clamped into the grid. */
static GhosttyPoint cell_at(const Pane *p, int x, int y) {
  int cx = (x - p->grid.x) / (app.cell_w > 0 ? app.cell_w : 1);
  int cy = (y - p->grid.y) / (app.cell_h > 0 ? app.cell_h : 1);
  if (cx < 0) cx = 0;
  if (cy < 0) cy = 0;
  if (cx >= p->cols) cx = p->cols - 1;
  if (cy >= p->rows) cy = p->rows - 1;
  GhosttyPoint pt = { .tag = GHOSTTY_POINT_TAG_VIEWPORT };
  pt.value.coordinate.x = (uint16_t)cx;
  pt.value.coordinate.y = (uint32_t)cy;
  return pt;
}

static void select_start(Pane *p, int x, int y) {
  GhosttyPoint pt = cell_at(p, x, y);
  GhosttyGridRef ref;
  GhosttySelection sel;
  pane_lock(p);
  ghostty_terminal_set(p->term, GHOSTTY_TERMINAL_OPT_SELECTION, NULL);
  if (p->anchor) { ghostty_tracked_grid_ref_free(p->anchor); p->anchor = NULL; }
  if (ghostty_terminal_grid_ref(p->term, pt, &ref) == GHOSTTY_SUCCESS) {
    if (clicks == 2) {
      GhosttyTerminalSelectWordOptions o = GHOSTTY_INIT_SIZED(GhosttyTerminalSelectWordOptions);
      o.ref = ref;
      if (ghostty_terminal_select_word(p->term, &o, &sel) == GHOSTTY_SUCCESS)
        ghostty_terminal_set(p->term, GHOSTTY_TERMINAL_OPT_SELECTION, &sel);
    } else if (clicks == 3) {
      GhosttyTerminalSelectLineOptions o = GHOSTTY_INIT_SIZED(GhosttyTerminalSelectLineOptions);
      o.ref = ref;
      if (ghostty_terminal_select_line(p->term, &o, &sel) == GHOSTTY_SUCCESS)
        ghostty_terminal_set(p->term, GHOSTTY_TERMINAL_OPT_SELECTION, &sel);
    } else {
      if (ghostty_terminal_grid_ref_track(p->term, pt, &p->anchor) != GHOSTTY_SUCCESS) p->anchor = NULL;
    }
  }
  pane_unlock(p);
}

static void select_extend(Pane *p, int x, int y) {
  if (!p->anchor) return;
  GhosttyPoint pt = cell_at(p, x, y);
  GhosttySelection sel = { 0 };
  pane_lock(p);
  if (ghostty_tracked_grid_ref_snapshot(p->anchor, &sel.start) == GHOSTTY_SUCCESS &&
      ghostty_terminal_grid_ref(p->term, pt, &sel.end) == GHOSTTY_SUCCESS) {
    sel.rectangle = GetKeyState(VK_MENU) < 0;
    ghostty_terminal_set(p->term, GHOSTTY_TERMINAL_OPT_SELECTION, &sel);
  }
  pane_unlock(p);
}

static void scroll(Pane *p, intptr_t rows) {
  GhosttyTerminalScrollViewport v = { .tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_DELTA };
  v.value.delta = rows;
  pane_lock(p);
  ghostty_terminal_scroll_viewport(p->term, v);
  pane_unlock(p);
}

/* Ctrl+click on an OSC 8 hyperlink. Only web links: a program chooses the
 * target, so anything that could launch something local is refused. */
static bool open_link(Pane *p, int x, int y) {
  GhosttyPoint pt = cell_at(p, x, y);
  GhosttyGridRef ref;
  uint8_t uri[2048];
  size_t n = 0;
  pane_lock(p);
  bool ok = ghostty_terminal_grid_ref(p->term, pt, &ref) == GHOSTTY_SUCCESS &&
            ghostty_grid_ref_hyperlink_uri(&ref, uri, sizeof uri, &n) == GHOSTTY_SUCCESS;
  pane_unlock(p);
  if (!ok || !n || n >= sizeof uri) return false;
  if (!((n > 7 && memcmp(uri, "http://", 7) == 0) || (n > 8 && memcmp(uri, "https://", 8) == 0))) {
    app_toast(L"Only http and https links are opened");
    return true;
  }
  wchar_t w[2048];
  int wn = MultiByteToWideChar(CP_UTF8, 0, (const char *)uri, (int)n, w, 2047);
  if (wn <= 0) return false;
  w[wn] = 0;
  ShellExecuteW(app.hwnd, L"open", w, NULL, NULL, SW_SHOWNORMAL);
  return true;
}

static void focus_pane(Pane *p) {
  if (cur_tab()->focus == p->id) return;
  cur_tab()->focus = p->id;
  pane_lock(p);
  status_seen(&p->status);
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

static void button_down(HWND h, GhosttyMouseButton button, int x, int y) {
  if (app.palette.open) {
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
    }
    app_redraw();
    return;
  }
  if (button == GHOSTTY_MOUSE_BUTTON_LEFT && !cur_tab()->zoomed) {
    int node = layout_divider_at(&cur_tab()->layout, x, y, app_scale(3));
    if (node >= 0) {
      drag = DRAG_DIVIDER;
      drag_node = node;
      SetCapture(h);
      return;
    }
  }
  Pane *p = pane_at(x, y);
  if (!p) return;
  bool was_focused = cur_tab()->focus == p->id;
  focus_pane(p);

  if (tracking(p)) {
    drag = DRAG_REPORT;
    drag_pane = p->id;
    drag_button = button;
    SetCapture(h);
    report(p, GHOSTTY_MOUSE_ACTION_PRESS, button, x, y, true);
    return;
  }
  if (button == GHOSTTY_MOUSE_BUTTON_LEFT) {
    if ((GetKeyState(VK_CONTROL) < 0) && open_link(p, x, y)) return;
    ULONGLONG now = GetTickCount64();
    bool near_last = abs(x - last_click_pos.x) < app.cell_w && abs(y - last_click_pos.y) < app.cell_h;
    clicks = near_last && now - last_click <= GetDoubleClickTime() ? clicks % 3 + 1 : 1;
    last_click = now;
    last_click_pos.x = x;
    last_click_pos.y = y;
    select_start(p, x, y);
    drag = DRAG_SELECT;
    drag_pane = p->id;
    SetCapture(h);
    app_redraw();
  } else if (button == GHOSTTY_MOUSE_BUTTON_RIGHT) {
    if (app.set.right_click == RCLICK_MENU) { context_menu(p, x, y); return; }
    if (app.set.right_click == RCLICK_COPY_PASTE) {
      GhosttySelection sel;
      pane_lock(p);
      bool has = ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_SELECTION, &sel) == GHOSTTY_SUCCESS;
      pane_unlock(p);
      if (has) {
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
  if (d == DRAG_NONE) return;
  if (d == DRAG_REPORT && button != drag_button) return;
  drag = DRAG_NONE;
  ReleaseCapture();
  Pane *p = pane_by_id(drag_pane);
  if (d == DRAG_REPORT && p) report(p, GHOSTTY_MOUSE_ACTION_RELEASE, button, x, y, false);
  if (d == DRAG_SELECT && p && app.set.copy_on_select) {
    GhosttySelection sel;
    pane_lock(p);
    bool has = ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_SELECTION, &sel) == GHOSTTY_SUCCESS;
    pane_unlock(p);
    if (has) input_copy(p);
  }
}

/* Redraws when the mouse moves onto or off something that lights up. */
static void hover(int x, int y) {
  int before = render_hover_at(app.hover.x, app.hover.y);
  app.hover.x = x;
  app.hover.y = y;
  if (render_hover_at(x, y) != before) app_redraw();
}

static void moved(int x, int y) {
  last_pos.x = x;
  last_pos.y = y;
  if (app.palette.open) return;
  hover(x, y);
  if (drag == DRAG_DIVIDER) {
    layout_drag_divider(&cur_tab()->layout, drag_node, x, y);
    app_relayout();
    app_redraw();
    return;
  }
  Pane *p = drag != DRAG_NONE ? pane_by_id(drag_pane) : pane_at(x, y);
  if (!p) return;
  if (drag == DRAG_SELECT) {
    select_extend(p, x, y);
    app_redraw();
  } else if (drag == DRAG_REPORT) {
    report(p, GHOSTTY_MOUSE_ACTION_MOTION, drag_button, x, y, true);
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
  if (app.palette.open) { palette_wheel(notches > 0 ? -1 : 1); return; }
  if (GetKeyState(VK_CONTROL) < 0) {
    action_run(notches > 0 ? ACT_FONT_BIGGER : ACT_FONT_SMALLER);
    return;
  }
  Pane *p = pane_at(pt.x, pt.y);
  if (!p) return;
  int steps = notches > 0 ? notches : -notches;
  if (steps > 10) steps = 10;
  if (tracking(p)) {
    for (int i = 0; i < steps; i++)
      report(p, GHOSTTY_MOUSE_ACTION_PRESS,
             notches > 0 ? GHOSTTY_MOUSE_BUTTON_FOUR : GHOSTTY_MOUSE_BUTTON_FIVE, pt.x, pt.y, false);
    return;
  }
  GhosttyTerminalScreen screen = GHOSTTY_TERMINAL_SCREEN_PRIMARY;
  GhosttyTerminalModeConfig app_cursor = { .mode = ghostty_mode_new(1, false) };
  pane_lock(p);
  ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_ACTIVE_SCREEN, &screen);
  ghostty_terminal_get(p->term, GHOSTTY_TERMINAL_DATA_MODE, &app_cursor);
  pane_unlock(p);
  int lines = steps * app.set.scroll_lines;
  if (screen == GHOSTTY_TERMINAL_SCREEN_ALTERNATE) {
    /* full-screen programs have no scrollback: send arrow keys (less, man) */
    const char *seq = notches > 0 ? (app_cursor.value ? "\x1bOA" : "\x1b[A")
                                  : (app_cursor.value ? "\x1bOB" : "\x1b[B");
    for (int i = 0; i < lines; i++) pane_write(p, seq, 3);
    return;
  }
  scroll(p, notches > 0 ? -lines : lines);
  if (drag == DRAG_SELECT && p->id == drag_pane) select_extend(p, pt.x, pt.y);
  app_redraw();
}

void mouse_tick(void) {
  /* dragging a selection above or below the pane keeps scrolling */
  if (drag != DRAG_SELECT) return;
  Pane *p = pane_by_id(drag_pane);
  if (!p) return;
  int dir = last_pos.y < p->grid.y ? -1 : last_pos.y >= p->grid.y + p->grid.h ? 1 : 0;
  if (!dir) return;
  scroll(p, dir);
  select_extend(p, last_pos.x, last_pos.y);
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
    case WM_CAPTURECHANGED: drag = DRAG_NONE; return true;
    default: return false;
  }
}
