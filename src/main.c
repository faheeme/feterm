/*
 * Application entry point: CLI, window, event loop, and the glue between
 * panes (shell sessions), tabs/splits, input and the renderer.
 */
#include <time.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#ifdef __APPLE__
#include <unistd.h>
#endif

#include "app/banner.h"
#include "app/layout.h"
#include "app/pane.h"
#include "config/config.h"
#include "config/paths.h"
#include "config/theme.h"
#include "config/watch.h"
#include "highlight/highlight.h"
#include "input/click.h"
#include "input/keybind.h"
#include "input/keys.h"
#include "input/mouse.h"
#include "platform/platform.h"
#include "render/font.h"
#include "remote/remote.h"
#include "render/renderer.h"
#include "sessions/felogin.h"
#include "sessions/launch.h"
#include "sessions/serial.h"
#include "sessions/telnet.h"
#include "ui/files.h"
#include "ui/linetext.h"
#include "ui/paint.h"
#include "ui/scrollbar.h"
#include "ui/search.h"
#include "ui/selection.h"
#include "ui/sidebar.h"
#include "ui/tabbar.h"
#include "ui/url.h"
#include "update/updater.h"
#include "util/log.h"
#include "util/mem.h"
#include "util/os.h"
#include "util/spawn.h"
#include "util/str.h"
#include "vt/term.h"

#define BLINK_MS           530u
#define BLINK_IDLE_MS      15000u
#define BELL_MS            150u
#define SYNC_TIMEOUT_MS    200u
#define TOAST_MS           1800u
#define RELOAD_DEBOUNCE_MS 250u
#define NOTIFY_INTERVAL_MS 2000u
#define MAX_PANES          60u      /* each pane needs one watched fd */
#define RESIZE_STEP        0.05f
#define DIVIDER_SLOP       4
#define RECONNECT_MIN_MS   2000u
#define RECONNECT_MAX_MS   60000u
#define STABLE_SESSION_MS  120000u   /* a connection this old resets the reconnect backoff */

typedef struct cli_opts {
    const char *const *exec_argv;   /* points into main's argv (NULL-terminated) */
    const char        *config_path;
    const char        *workdir;
    const char        *title;
    const char        *app_id;
    bool               hold;
    bool               verbose;
} cli_opts;

typedef struct app {
    cli_opts      cli;
    te_config     cfg;
    te_theme      theme;
    te_platform  *plat;
    te_font      *font;
    te_font      *ui_font;      /* sidebar, menus, dialogs: the configured size, never zoomed */
    te_renderer  *ren;
    te_layout     layout;
    uint32_t      next_pane_id;
    te_urlfinder *urls;

    float         scale;
    float         font_pt;
    int           width, height;
    bool          running;
    bool          focused;
    bool          suppress_text;
    bool          need_render;
    float         wheel_accum;
    int           exit_status;

    /* Update check (Windows only; upd stays nullptr elsewhere) */
    te_updater     *upd;
    te_update_state upd_state;
    char            upd_state_path[TE_PATH_MAX];
    uint64_t        upd_due_ms;        /* when the automatic check runs; 0 none */
    bool            upd_manual;        /* asked for: also report "up to date" and errors */
    bool            upd_downloading;
    bool            upd_offer_pending; /* another question was open: offer when it closes */
    bool            upd_install_pending;
    te_version      upd_version;       /* the version on offer */

    uint64_t      last_input_ms;
    bool          cursor_on;
    uint64_t      last_bell_ms;
    uint64_t      last_notify_ms;

    char          toast[128];
    uint64_t      toast_until_ms;

    /* Mouse */
    te_pane      *mouse_pane;        /* pane that received the press */
    te_pane      *pane_drag;         /* pane being dragged onto another (PANE_DRAG_MODS + left) */
    te_pane      *pane_drop;         /* pane under the pointer while dragging */
    bool          press_valid;       /* primary button down, not dragged yet */
    uint16_t      press_col, press_row;
    uint32_t      press_mods;
    bool          sel_pending;
    bool          link_click;
    uint8_t       buttons_held;
    bool          mouse_reported;
    uint16_t      last_mouse_col, last_mouse_row;
    te_url_hit    hover;
    bool          hover_valid;
    te_pane      *hover_pane;
    te_node      *drag_split;        /* divider being dragged */
    te_pane      *sbar_drag;         /* pane whose scrollbar thumb is being dragged */
    float         sbar_grab;         /* pointer offset from the thumb's top edge */
    te_pane      *sbar_hover;        /* pane whose scrollbar is under the pointer */

    /* Paste confirmation */
    char         *pending_paste;
    uint32_t      paste_pane_id;
    char          modal[160];

    te_watch      watch;
    int           watch_tag;
    uint64_t      reload_due_ms;

    float         opacity;           /* cfg.opacity, or 1.0 when the desktop cannot show it */

    char          tab_title_buf[TE_MAX_TABS][96];
    const char   *tab_titles[TE_MAX_TABS];
    uint32_t      tab_colors[TE_MAX_TABS];
    te_tabbar_ui  tb;                /* tab menu, rename in place, drag, close-tabs question */

    /* Sidebar and sessions */
    te_sidebar    sb;
    bool          sb_ready;
    char          self_exe[TE_PATH_MAX];
    char          control_dir[TE_PATH_MAX];   /* "" when SSH connection sharing is unavailable */

    /* File browser connections, one per SSH pane that has shown the Files tab */
    struct {
        uint32_t   pane_id;
        te_remote *r;
        char       last_cwd[1024];   /* last folder the remote shell reported (OSC 7) */
    } remotes[MAX_PANES];
    char          edit_root[TE_PATH_MAX];      /* private folder for edit-locally copies */
    char          download_dir[1024];          /* expanded [files] download_dir */
} app;

static void drop_remote(app *a, uint32_t pane_id);

/* ------------------------------------------------------------------------- */
/* CLI */

static void usage(FILE *fp)
{
    fprintf(fp,
            "Usage: %s [options] [-e command [args...]]\n"
            "  -e, --exec CMD...     run CMD instead of the login shell (must be last)\n"
            "  -d, --directory DIR   start in DIR\n"
            "  -c, --config FILE     use FILE instead of ~/.config/%s/config.ini\n"
            "  -T, --title TITLE     initial window title\n"
            "      --class ID        application id / WM_CLASS\n"
            "      --hold            keep panes open after their command exits\n"
            "      --verbose         debug logging\n"
            "  -v, --version         print version\n"
            "  -h, --help            this help\n",
            APP_NAME, APP_NAME);
}

/* Returns 0 to continue, 1 to exit successfully, -1 on error. */
static int parse_cli(int argc, char **argv, cli_opts *o)
{
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        bool has_next = i + 1 < argc;
        if (strcmp(a, "-e") == 0 || strcmp(a, "--exec") == 0) {
            if (!has_next) {
                fprintf(stderr, "%s: %s needs a command\n", APP_NAME, a);
                return -1;
            }
            o->exec_argv = (const char *const *)&argv[i + 1];
            return 0;
        } else if ((strcmp(a, "-d") == 0 || strcmp(a, "--directory") == 0) && has_next) {
            o->workdir = argv[++i];
        } else if ((strcmp(a, "-c") == 0 || strcmp(a, "--config") == 0) && has_next) {
            o->config_path = argv[++i];
        } else if ((strcmp(a, "-T") == 0 || strcmp(a, "--title") == 0) && has_next) {
            o->title = argv[++i];
        } else if (strcmp(a, "--class") == 0 && has_next) {
            o->app_id = argv[++i];
        } else if (strcmp(a, "--hold") == 0) {
            o->hold = true;
        } else if (strcmp(a, "--verbose") == 0) {
            o->verbose = true;
        } else if (strcmp(a, "-v") == 0 || strcmp(a, "--version") == 0) {
            printf("%s %s\n", APP_DISPLAY_NAME, APP_VERSION);
            return 1;
        } else if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            usage(stdout);
            return 1;
        } else {
            fprintf(stderr, "%s: unknown or incomplete option '%s'\n", APP_NAME, a);
            usage(stderr);
            return -1;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Small helpers */

static te_pane *focus_pane(const app *a)
{
    return layout_focus(&a->layout);
}

static void show_toast(app *a, const char *msg)
{
    if (str_copy(a->toast, sizeof a->toast, msg) == TE_ERR_INVAL) {
        return;
    }
    a->toast_until_ms = plat_ticks_ms() + TOAST_MS;
    a->need_render = true;
    LOG_D("toast: %s", a->toast);
}

static void note_input(app *a)
{
    a->last_input_ms = plat_ticks_ms();
    te_pane *f = layout_focus(&a->layout);
    if (f != nullptr) {
        f->last_input_ms = a->last_input_ms;   /* anti-idle counts from real typing only */
    }
    a->cursor_on = true;
    a->need_render = true;
}

static int padding_px(const app *a)
{
    return (int)lroundf((float)a->cfg.padding * a->scale);
}

/* The tab bar's height with ntabs tabs open. */
static int tab_bar_height_for(const app *a, size_t ntabs)
{
    bool show = a->cfg.tab_bar == TE_TABBAR_ALWAYS || (a->cfg.tab_bar == TE_TABBAR_AUTO && ntabs > 1);
    return show ? (int)lroundf((float)font_metrics(a->font)->cell_h * 1.6f) : 0;
}

static int tab_bar_height(const app *a)
{
    return tab_bar_height_for(a, a->layout.ntabs);
}

/* The font a pane draws with: its own when it is zoomed, else the window's. */
static te_font *pane_font(const app *a, const te_pane *p)
{
    return p != nullptr && p->font != nullptr ? p->font : a->font;
}

static void grid_for_rect(const app *a, const te_font *font, int w, int h, uint16_t *cols, uint16_t *rows)
{
    const te_font_metrics *m = font_metrics(font);
    int pad = padding_px(a);
    int c = (w - 2 * pad) / (m->cell_w > 0 ? m->cell_w : 1);
    int r = (h - 2 * pad) / (m->cell_h > 0 ? m->cell_h : 1);
    *cols = (uint16_t)TE_CLAMP(c, 2, 2000);
    *rows = (uint16_t)TE_CLAMP(r, 1, 1000);
}

static const char *pane_title(const te_pane *p)
{
    const char *t = term_title(p->term);
    if (t != nullptr && t[0] != '\0') {
#ifdef _WIN32
        /* ConPTY titles a console with its program's full path: show just "pwsh.exe". */
        size_t n = strlen(t);
        const char *slash = strrchr(t, '\\');
        if (slash != nullptr && n > 4 && _stricmp(t + n - 4, ".exe") == 0 && os_path_is_absolute(t)) {
            return slash + 1;
        }
#endif
        return t;
    }
    return p->sess != nullptr ? p->sess->s.name : "shell";
}

/* Tab label: a session's name, so tabs stay recognisable whatever the remote prompt sets. */
static const char *tab_label(const te_pane *p)
{
    return p->sess != nullptr ? p->sess->s.name : pane_title(p);
}

/* "FEterm | <session name>", or the shell's own title for a plain local shell. --title wins as is. */
static void update_window_title(app *a)
{
    te_pane *p = focus_pane(a);
    if (p == nullptr) {
        plat_set_title(a->plat, APP_DISPLAY_NAME);
        return;
    }
    if (a->cli.title != nullptr && term_title(p->term)[0] == '\0') {
        plat_set_title(a->plat, a->cli.title);
        return;
    }
    char title[512] = { 0 };
    tabbar_window_title(title, sizeof title, tab_label(p), p->exited || p->disconnected);
    plat_set_title(a->plat, title);
}

/* The sidebar's place in the window for the current size and font. */
static void layout_sidebar(app *a)
{
    if (!a->sb_ready || a->ren == nullptr) {
        return;
    }
    te_painter p;
    renderer_painter(a->ren, a->scale, &p);
    sidebar_layout(&a->sb, &p, (float)a->width, (float)a->height);
}

/* Horizontal extent of the terminal area (everything but the sidebar). */
static void term_area(const app *a, int *x, int *w)
{
    int sx = a->sb_ready ? (int)sidebar_term_x(&a->sb) : 0;
    int sw = a->sb_ready ? (int)sidebar_width(&a->sb) : 0;
    *x = sx;
    *w = a->width - sw > 1 ? a->width - sw : 1;
}

/* Recompute pane rectangles and resize every terminal to its new grid. */
static void relayout(app *a)
{
    layout_sidebar(a);
    int bar = tab_bar_height(a);
    int ax = 0;
    int aw = 0;
    term_area(a, &ax, &aw);
    layout_compute(&a->layout, ax, bar, aw, a->height - bar);
    te_pane *all[MAX_PANES] = { 0 };
    size_t n = layout_all_panes(&a->layout, all, TE_ARRAY_LEN(all));
    int pad = padding_px(a);
    for (size_t i = 0; i < n; i++) {
        te_pane *p = all[i];
        int r[4] = { ax, bar, aw, a->height - bar };
        if (!layout_pane_rect(&a->layout, p, r)) {
            continue;
        }
        int x = r[0], y = r[1], w = r[2], h = r[3];
        p->x = x;
        p->y = y;
        p->w = w;
        p->h = h;
        uint16_t cols = 0;
        uint16_t rows = 0;
        grid_for_rect(a, pane_font(a, p), w, h, &cols, &rows);
        (void)pane_resize(p, cols, rows, (uint16_t)TE_CLAMP(w - 2 * pad, 0, UINT16_MAX),
                          (uint16_t)TE_CLAMP(h - 2 * pad, 0, UINT16_MAX));
    }
    a->hover_valid = false;
    a->need_render = true;
}

static void apply_size(app *a)
{
    int w = 0;
    int h = 0;
    plat_drawable_size(a->plat, &w, &h);
    if (w <= 0 || h <= 0) {
        return;
    }
    a->width = w;
    a->height = h;
    relayout(a);
}

[[nodiscard]] static te_err load_font(app *a)
{
    float px = a->font_pt * 96.0f / 72.0f * a->scale;
    te_font *nf = nullptr;
    te_err rc = font_create(&nf, a->cfg.font_family, px, a->cfg.line_height);
    if (rc != TE_OK) {
        return rc;
    }
    if (a->ren != nullptr) {
        renderer_set_font(a->ren, nf);
    }
    font_destroy(&a->font);
    a->font = nf;
    return TE_OK;
}

/* The UI font follows the configured size and the DPI, never the zoom. */
[[nodiscard]] static te_err load_ui_font(app *a)
{
    float px = a->cfg.font_size * 96.0f / 72.0f * a->scale;
    te_font *nf = nullptr;
    te_err rc = font_create(&nf, a->cfg.font_family, px, a->cfg.line_height);
    if (rc != TE_OK) {
        return rc;
    }
    if (a->ren != nullptr) {
        renderer_set_ui_font(a->ren, nf);
    }
    font_destroy(&a->ui_font);
    a->ui_font = nf;
    return TE_OK;
}

/* Give p its own font at pt points, or back the window's font when pt is the window's size. */
[[nodiscard]] static te_err set_pane_font(app *a, te_pane *p, float pt)
{
    te_font *nf = nullptr;
    if (pt != a->font_pt) {
        te_err rc = font_create(&nf, a->cfg.font_family, pt * 96.0f / 72.0f * a->scale, a->cfg.line_height);
        if (rc != TE_OK) {
            return rc;
        }
    }
    te_font *old = p->font;
    p->font = nf;
    p->font_pt = nf != nullptr ? pt : 0.0f;
    if (old != nullptr) {
        renderer_forget_font(a->ren, old);
        font_destroy(&old);
    }
    return TE_OK;
}

static void drop_pane_font(app *a, te_pane *p)
{
    (void)set_pane_font(a, p, a->font_pt);   /* the window's size: frees, never fails */
}

/* After the window's font changed (config reload, DPI): rebuild the zoomed panes' fonts. */
static void reload_pane_fonts(app *a)
{
    te_pane *all[MAX_PANES] = { 0 };
    size_t n = layout_all_panes(&a->layout, all, TE_ARRAY_LEN(all));
    for (size_t i = 0; i < n; i++) {
        if (all[i]->font != nullptr && set_pane_font(a, all[i], all[i]->font_pt) != TE_OK) {
            drop_pane_font(a, all[i]);
        }
    }
}

/* Zoom the focused pane only; the others, the tab bar and the sidebar keep their size. */
static void zoom(app *a, float delta, bool reset)
{
    te_pane *p = focus_pane(a);
    if (p == nullptr) {
        return;
    }
    float cur = p->font != nullptr ? p->font_pt : a->font_pt;
    float pt = reset ? a->font_pt : TE_CLAMP(cur + delta, 5.0f, 72.0f);
    if (pt == cur) {
        return;
    }
    if (set_pane_font(a, p, pt) != TE_OK) {
        LOG_W("could not load font at %.1fpt", (double)pt);
        return;
    }
    relayout(a);
    char msg[48] = { 0 };
    (void)str_fmt(msg, sizeof msg, "Zoom %d%%", (int)lroundf(pt * 100.0f / a->font_pt));
    show_toast(a, msg);
}

/* ------------------------------------------------------------------------- */
/* Terminal host callbacks (user = the pane) */

static void host_title(void *user, const char *utf8)
{
    te_pane *p = user;
    app *a = p->owner;
    (void)utf8;
    if (p == focus_pane(a)) {
        update_window_title(a);
    }
    a->need_render = true;   /* tab titles */
}

static void host_bell(void *user)
{
    te_pane *p = user;
    app *a = p->owner;
    uint64_t now = plat_ticks_ms();
    if (now - a->last_bell_ms < 100) {
        return;   /* rate-limit bell storms */
    }
    a->last_bell_ms = now;
    if (a->cfg.bell == TE_BELL_NONE) {
        return;
    }
    p->bell_until_ms = now + BELL_MS;
    a->need_render = true;
    if (a->cfg.bell == TE_BELL_URGENT && !a->focused) {
        plat_bell(a->plat);
    }
}

static void host_clipboard(void *user, const char *utf8)
{
    te_pane *p = user;
    app *a = p->owner;
    if (a->cfg.osc52_write) {
        plat_clipboard_set(a->plat, utf8);
    }
}

static void host_cell_size(void *user, uint16_t *w, uint16_t *h)
{
    te_pane *p = user;
    app *a = p->owner;
    const te_font_metrics *m = font_metrics(pane_font(a, p));
    *w = (uint16_t)TE_CLAMP(m->cell_w, 0, UINT16_MAX);
    *h = (uint16_t)TE_CLAMP(m->cell_h, 0, UINT16_MAX);
}

static void host_notify(void *user, const char *title, const char *body)
{
    te_pane *p = user;
    app *a = p->owner;
    if (a->cfg.notifications == TE_NOTIFY_NEVER) {
        return;
    }
    if (a->cfg.notifications == TE_NOTIFY_UNFOCUSED && a->focused && p == focus_pane(a)) {
        return;   /* you are looking at it already */
    }
    uint64_t now = plat_ticks_ms();
    if (a->last_notify_ms != 0 && now - a->last_notify_ms < NOTIFY_INTERVAL_MS) {
        return;   /* rate limit: a program cannot flood the desktop */
    }
    a->last_notify_ms = now;
    const char *t = title != nullptr && title[0] != '\0' ? title : pane_title(p);
    char app_arg[64] = { 0 };
    if (str_fmt(app_arg, sizeof app_arg, "--app-name=%s", APP_NAME) != TE_OK) {
        return;
    }
    /* "--" ends option parsing: text starting with '-' cannot become an option. */
    const char *argv[] = { "notify-send", app_arg, "--", t, body != nullptr ? body : "", nullptr };
    if (spawn_detached(argv) != TE_OK) {
        LOG_D("notify-send unavailable");
    }
    if (!a->focused) {
        plat_bell(a->plat);
    }
}

/* ------------------------------------------------------------------------- */
/* Panes */

static te_pane *pane_by_tag(const app *a, int tag)
{
    te_pane *all[MAX_PANES] = { 0 };
    size_t n = layout_all_panes(&a->layout, all, TE_ARRAY_LEN(all));
    for (size_t i = 0; i < n; i++) {
        if (all[i]->tag == tag) {
            return all[i];
        }
    }
    return nullptr;
}

static te_pane *pane_by_id(const app *a, uint32_t id)
{
    te_pane *all[MAX_PANES] = { 0 };
    size_t n = layout_all_panes(&a->layout, all, TE_ARRAY_LEN(all));
    for (size_t i = 0; i < n; i++) {
        if (all[i]->id == id) {
            return all[i];
        }
    }
    return nullptr;
}

/* The pane's output: the pty descriptor (POSIX) or the ConPTY reader's ready event (Windows). */
static te_err watch_pty(app *a, te_pane *p)
{
#ifdef _WIN32
    return plat_watch_handle(a->plat, pty_ready_handle(&p->pty), &p->tag);
#else
    return plat_watch_fd(a->plat, p->pty.master_fd, &p->tag);
#endif
}

typedef enum { OPEN_TAB, OPEN_SPLIT_RIGHT, OPEN_SPLIT_DOWN } open_where;

/*
 * The size a new pane will have once it is placed (a new tab, or a split of the
 * focused pane), so its program starts at that size. Starting at another size and
 * resizing straight after makes the program (an SSH session's remote side) see a
 * size change it then has to redraw for.
 */
static void new_pane_rect(app *a, open_where where, int *w, int *h)
{
    int r[4] = { 0 };
    if (where != OPEN_TAB && focus_pane(a) != nullptr &&
        layout_split_rect(&a->layout, where == OPEN_SPLIT_RIGHT, r)) {
        *w = r[2];
        *h = r[3];
        return;
    }
    layout_sidebar(a);
    int ax = 0;
    int aw = 0;
    term_area(a, &ax, &aw);
    *w = aw;
    *h = a->height - tab_bar_height_for(a, a->layout.ntabs + 1);
}

/* Start a shell (or the -e command for the very first pane) in cwd, sized for where it goes. */
static te_pane *spawn_pane(app *a, const char *cwd, const char *const *argv, open_where where)
{
    if (layout_count_panes(&a->layout) >= MAX_PANES) {
        show_toast(a, "Too many panes");
        return nullptr;
    }
    int w = 0;
    int h = 0;
    new_pane_rect(a, where, &w, &h);
    int pad = padding_px(a);
    uint16_t cols = 0;
    uint16_t rows = 0;
    grid_for_rect(a, a->font, w, h, &cols, &rows);
    te_pane_spawn sp = {
        .id = ++a->next_pane_id,
        .owner = a,
        .cfg = &a->cfg,
        .theme = &a->theme,
        .host = {
            .set_title = host_title,
            .bell = host_bell,
            .clipboard_set = host_clipboard,
            .cell_size = host_cell_size,
            .notify = host_notify,
        },
        .argv = argv,
        .cwd = cwd,
        .cols = cols,
        .rows = rows,
        .px_w = (uint16_t)TE_CLAMP(w - 2 * pad, 0, UINT16_MAX),
        .px_h = (uint16_t)TE_CLAMP(h - 2 * pad, 0, UINT16_MAX),
    };
    te_pane *p = nullptr;
    te_err rc = pane_create(&p, &sp);
    if (rc != TE_OK) {
        LOG_E("cannot start a shell: %s", te_strerror(rc));
        show_toast(a, "Could not start a shell");
        return nullptr;
    }
    if (watch_pty(a, p) != TE_OK) {
        LOG_E("cannot watch the pty");
        pane_destroy(&p);
        return nullptr;
    }
    return p;
}

/* The welcome banner at the top of a new local shell (before its first prompt). */
static void show_banner(app *a, te_pane *p)
{
    if (!a->cfg.banner || p == nullptr) {
        return;
    }
    const te_font_metrics *m = font_metrics(pane_font(a, p));
    int cw = m->cell_w > 0 ? m->cell_w : 8;
    int ch = m->cell_h > 0 ? m->cell_h : 16;
    uint16_t rows = 2;
    /* A square logo two lines tall: as many columns as that height in cells. */
    uint16_t cols = (uint16_t)TE_CLAMP((rows * ch + cw / 2) / cw, 2, 8);
    const uint8_t *rgba = nullptr;
    size_t len = 0;
    int px = rows * ch > 64 ? 128 : 64;   /* sharp on HiDPI, small otherwise */
    if (!plat_logo_rgba(px, &rgba, &len) && !plat_logo_rgba(64, &rgba, &len)) {
        rgba = nullptr;
    }
    uint32_t side = rgba != nullptr ? (uint32_t)(len == 128u * 128u * 4u ? 128 : 64) : 0;
    char *text = nullptr;
    size_t n = 0;
    if (banner_build(rgba, len, side, cols, rows, &text, &n) == TE_OK) {
        term_feed(p->term, (const uint8_t *)text, n);
        TE_FREE(text);
    }
}

static void inherit_cwd(app *a, char *out, size_t outsz, const char **cwd)
{
    *cwd = nullptr;
    te_pane *f = focus_pane(a);
    if (f != nullptr && pane_cwd(f, out, outsz) == TE_OK) {
        *cwd = out;
    }
}

static void close_pane(app *a, te_pane *p)
{
    if (p == nullptr) {
        return;
    }
    if (p->exited) {
        a->exit_status = p->status;
    }
    if (a->mouse_pane == p) a->mouse_pane = nullptr;
    if (a->hover_pane == p) { a->hover_pane = nullptr; a->hover_valid = false; }
    if (a->pane_drag == p || a->pane_drop == p) { a->pane_drag = nullptr; a->pane_drop = nullptr; }
    if (a->sbar_drag == p) a->sbar_drag = nullptr;
    if (a->sbar_hover == p) a->sbar_hover = nullptr;
    a->drag_split = nullptr;
    if (a->pending_paste != nullptr && a->paste_pane_id == p->id) {
        TE_FREE(a->pending_paste);
        a->modal[0] = '\0';
    }
    drop_remote(a, p->id);   /* its file browser connection goes with it */
    if (p->tag >= 0) {
        plat_unwatch_fd(a->plat, p->tag);
    }
    size_t tabs_before = a->layout.ntabs;
    bool empty = layout_remove(&a->layout, p);
    if (a->layout.ntabs != tabs_before) {
        tabbar_reset(&a->tb);   /* tab positions changed under the menu, rename or drag */
    }
    drop_pane_font(a, p);
    pane_destroy(&p);
    if (empty) {
        a->running = false;
        return;
    }
    relayout(a);
    update_window_title(a);
}

static void new_tab(app *a)
{
    char buf[4096] = { 0 };
    const char *cwd = nullptr;
    inherit_cwd(a, buf, sizeof buf, &cwd);
    te_pane *p = spawn_pane(a, cwd, nullptr, OPEN_TAB);
    if (p == nullptr) {
        return;
    }
    if (layout_add_tab(&a->layout, p) != TE_OK) {
        show_toast(a, "Too many tabs");
        plat_unwatch_fd(a->plat, p->tag);
        pane_destroy(&p);
        return;
    }
    relayout(a);
    show_banner(a, p);   /* after its final size: a width change would drop the logo */
    update_window_title(a);
}

static void split(app *a, bool side_by_side)
{
    char buf[4096] = { 0 };
    const char *cwd = nullptr;
    inherit_cwd(a, buf, sizeof buf, &cwd);
    te_pane *p = spawn_pane(a, cwd, nullptr, side_by_side ? OPEN_SPLIT_RIGHT : OPEN_SPLIT_DOWN);
    if (p == nullptr) {
        return;
    }
    if (layout_split(&a->layout, p, side_by_side) != TE_OK) {
        show_toast(a, "Too many panes in this tab");
        plat_unwatch_fd(a->plat, p->tag);
        pane_destroy(&p);
        return;
    }
    relayout(a);
    show_banner(a, p);
    update_window_title(a);
}

/* ------------------------------------------------------------------------- */
/* Sessions */

static void apply_session_highlight(te_pane *p, const te_session *s)
{
    if (p->hl == nullptr || s->highlight[0] == '\0' || strcmp(s->highlight, "auto") == 0) {
        return;   /* the configured default (usually auto-detect) */
    }
    te_err rc = strcmp(s->highlight, "off") == 0 ? hl_set_mode(p->hl, TE_HL_OFF, nullptr)
                                                 : hl_set_mode(p->hl, TE_HL_PINNED, s->highlight);
    if (rc != TE_OK) {
        LOG_W("highlight profile '%s' not found; using auto-detection", s->highlight);
    }
    (void)hl_take_changed(p->hl);
}

static void host_sb_toast(void *user, const char *msg)
{
    show_toast(user, msg);
}

static void host_sb_copy(void *user, const char *text)
{
    app *a = user;
    plat_clipboard_set(a->plat, text);
    show_toast(a, "Copied");
}


/* ------------------------------------------------------------------------- */
/* FeLogin: automatic login from .feloginrc (see sessions/felogin.h) */

/* Absolute line number of the cursor's row. */
static uint64_t cursor_abs(const te_pane *p)
{
    uint16_t cx = 0;
    uint16_t cy = 0;
    term_cursor(p->term, &cx, &cy);
    uint64_t end = term_abs_end(p->term);
    uint16_t rows = term_rows(p->term);
    return end >= rows ? end - rows + cy : cy;
}

typedef enum { FL_REFUSE, FL_WITHOUT, FL_LOGIN } fl_prep;

/*
 * Read the credentials for session s into c. FL_REFUSE: do not connect (the
 * file is unsafe, or what it says can't be used); FL_WITHOUT: connect without
 * logging in (no file, or nothing for this host). A session's own user name
 * wins; one from the file fills eff->user when the session has none.
 */
static fl_prep felogin_prepare(app *a, const te_session *s, te_session_eff *eff, te_felogin_cred *c)
{
    char path[TE_PATH_MAX] = { 0 };
    char why[192] = { 0 };
    char msg[240] = { 0 };
    felogin_cred_wipe(c);
    if (felogin_path(a->cfg.felogin_file, a->cli.config_path, path, sizeof path) != TE_OK) {
        show_toast(a, "FeLogin: felogin_file must be an absolute path");
        return FL_REFUSE;
    }
    te_err rc = felogin_lookup(path, s->host, c, why, sizeof why);
    if (rc == TE_ERR_NOTFOUND) {
        LOG_W("FeLogin: %s not found", path);
        show_toast(a, "FeLogin: no " TE_FELOGIN_FILE " file; connecting without it");
        return FL_WITHOUT;
    }
    if (rc != TE_OK) {
        LOG_W("FeLogin: refusing %s: %s", path, why);
        (void)str_fmt(msg, sizeof msg, "FeLogin: " TE_FELOGIN_FILE " refused: %s", why);
        show_toast(a, msg);
        felogin_cred_wipe(c);
        return FL_REFUSE;
    }
    if (!c->matched) {
        (void)str_fmt(msg, sizeof msg, "FeLogin: nothing for %s; connecting without it", s->host);
        show_toast(a, msg);
        felogin_cred_wipe(c);
        return FL_WITHOUT;
    }
    if (eff->user[0] == '\0' && c->user[0] != '\0') {
        if (s->type == TE_SESS_SSH && !session_user_valid(c->user)) {
            show_toast(a, "FeLogin: that user name can't be used with SSH");
            felogin_cred_wipe(c);
            return FL_REFUSE;
        }
        (void)str_copy(eff->user, sizeof eff->user, c->user);
    }
    if (eff->user[0] != '\0') {
        (void)str_copy(c->user, sizeof c->user, eff->user);
    }
    return FL_LOGIN;
}

/* Start watching pane p's new connection with the credentials in c (wiped here). */
static void felogin_begin(app *a, te_pane *p, te_felogin_cred *c)
{
    felogin_free(&p->felogin);
    te_felogin *f = te_calloc(1, sizeof *f);
    if (f == nullptr) {
        felogin_cred_wipe(c);
        show_toast(a, "FeLogin: out of memory");
        return;
    }
    const char *vendor = p->sess->eff.vendor[0] != '\0' ? p->sess->eff.vendor : p->sess->s.vendor;
    bool allow_enable = strcmp(vendor, "juniper") != 0;   /* Junos has no Cisco-style enable */
    felogin_start(f, c, allow_enable, cursor_abs(p), plat_ticks_ms());
    felogin_cred_wipe(c);
    p->felogin = f;
}

static void felogin_act(app *a, te_pane *p, te_fl_action act)
{
    char msg[128] = { 0 };
    switch (act) {
    case TE_FL_SEND_USER:
    case TE_FL_SEND_PASS:
    case TE_FL_SEND_ENABLE:
    case TE_FL_SEND_ENABLE_PASS: {
        const char *ans = felogin_answer(p->felogin, act);
        pane_queue(p, ans, strlen(ans));
        pane_queue(p, "\r", 1);
        break;
    }
    case TE_FL_DONE:
        (void)str_fmt(msg, sizeof msg, "FeLogin: logged in to %s", p->sess != nullptr ? p->sess->s.name : "the device");
        show_toast(a, msg);
        felogin_free(&p->felogin);
        break;
    case TE_FL_ABORT:
        (void)str_fmt(msg, sizeof msg, "FeLogin stopped: %s", felogin_reason(p->felogin));
        show_toast(a, msg);
        felogin_free(&p->felogin);
        break;
    case TE_FL_NONE:
    default:
        break;
    }
}

/* The user typed into p: a login in progress there hands over to them. */
static void felogin_user_typed(app *a, te_pane *p)
{
    if (p != nullptr && p->felogin != nullptr) {
        felogin_free(&p->felogin);
        show_toast(a, "FeLogin stopped: you typed");
    }
}

/* Read the new screen lines of every pane with a login in progress and answer its
 * prompts. Returns the milliseconds until the next timeout check, or -1. */
static int service_felogin(app *a, uint64_t now)
{
    int timeout = -1;
    te_pane *all[MAX_PANES] = { 0 };
    size_t n = layout_all_panes(&a->layout, all, TE_ARRAY_LEN(all));
    for (size_t i = 0; i < n; i++) {
        te_pane *p = all[i];
        if (p->felogin == nullptr) {
            continue;
        }
        if (p->exited || p->disconnected) {
            felogin_free(&p->felogin);   /* the connection ended; a reconnect starts a new login */
            continue;
        }
        te_felogin *f = p->felogin;
        te_fl_action act = TE_FL_NONE;
        if (!term_modes(p->term)->alt_screen) {
            uint64_t cur = cursor_abs(p);
            uint64_t first = TE_MAX(f->next_abs, term_abs_first(p->term));
            if (cur > first && cur - first > 500) {
                first = cur - 500;   /* a flood: the prompt is near the end anyway */
            }
            char text[TE_FELOGIN_TEXT_MAX] = { 0 };
            te_textpos map[TE_FELOGIN_TEXT_MAX] = { 0 };
            for (uint64_t ab = first; ab <= cur && act == TE_FL_NONE; ab++) {
                const te_line *l = term_abs_line(p->term, ab);
                text[0] = '\0';
                if (l != nullptr && l->cells != nullptr) {
                    (void)linetext_append(l->cells, linetext_trimmed(l->cells, l->cols), 0, text, map, 0, sizeof text);
                }
                act = felogin_line(f, ab, text, ab == cur, now);
            }
            explicit_bzero(text, sizeof text);
            if (act == TE_FL_NONE || act == TE_FL_SEND_USER || act == TE_FL_SEND_PASS ||
                act == TE_FL_SEND_ENABLE || act == TE_FL_SEND_ENABLE_PASS) {
                f->next_abs = cur;   /* the cursor's line is read again: more may arrive on it */
            }
        }
        if (act == TE_FL_NONE) {
            act = felogin_tick(f, now);
        }
        if (act != TE_FL_NONE) {
            felogin_act(a, p, act);
            a->need_render = true;
        }
        if (p->felogin != nullptr) {
            uint64_t wait = p->felogin->deadline_ms > now ? p->felogin->deadline_ms - now : 0;
            int w = wait > (uint64_t)INT32_MAX ? INT32_MAX : (int)wait;
            timeout = timeout < 0 || w < timeout ? w : timeout;
        }
    }
    return timeout;
}

/* Start a session in a new pane: a new tab, or a split of the focused pane. With
 * login, FeLogin answers its login prompts from .feloginrc. */
static void open_session(app *a, const te_session *s, const te_session_eff *eff, open_where where, bool login)
{
    char msg[160] = { 0 };
    te_felogin_cred cred = { 0 };
    te_session_eff e2 = *eff;
    bool use_login = false;
    if (login) {
        if (!a->cfg.felogin || (s->type != TE_SESS_SSH && s->type != TE_SESS_TELNET)) {
            show_toast(a, "FeLogin is off: set felogin = true under [sessions]");
            return;
        }
        fl_prep fp = felogin_prepare(a, s, &e2, &cred);
        if (fp == FL_REFUSE) {
            return;
        }
        use_login = fp == FL_LOGIN;
    }
    eff = &e2;
    te_pane_session *ps = te_calloc(1, sizeof *ps);
    if (ps == nullptr) {
        felogin_cred_wipe(&cred);
        show_toast(a, "Out of memory");
        return;
    }
    ps->s = *s;
    ps->eff = *eff;
    ps->felogin = login;
    te_launch_opts lo = {
        .self_exe = a->self_exe[0] != '\0' ? a->self_exe : nullptr,
        .control_dir = a->control_dir[0] != '\0' ? a->control_dir : nullptr,
        .keepalive = a->cfg.keepalive,
    };
    te_err rc = launch_build(s, eff, &lo, &ps->launch);
    if (rc != TE_OK) {
        (void)str_fmt(msg, sizeof msg, "Cannot start %s: %s", s->name, te_strerror(rc));
        show_toast(a, msg);
        felogin_cred_wipe(&cred);
        TE_FREE(ps);
        return;
    }
    const char *const *argv = ps->launch.argc > 0 ? ps->launch.argv : nullptr;
    bool split_pane = where != OPEN_TAB && focus_pane(a) != nullptr;
    te_pane *p = spawn_pane(a, ps->launch.cwd[0] != '\0' ? ps->launch.cwd : nullptr, argv,
                            split_pane ? where : OPEN_TAB);
    if (p == nullptr) {
        felogin_cred_wipe(&cred);
        TE_FREE(ps);
        return;
    }
    p->sess = ps;   /* the pane owns it now; argv points into it, for reconnecting */
    ps = nullptr;
    if (use_login) {
        felogin_begin(a, p, &cred);
    }
    if (s->fixed_width && (s->type == TE_SESS_SSH || s->type == TE_SESS_TELNET)) {
        p->fixed_cols = term_cols(p->term);   /* the width it logs in with, already its final one */
    }
    bool banner = s->type == TE_SESS_LOCAL && s->command[0] == '\0';   /* a saved local shell starts like any other */
    p->started_ms = plat_ticks_ms();
    p->last_input_ms = p->started_ms;
    apply_session_highlight(p, s);
    te_err lr = split_pane ? layout_split(&a->layout, p, where == OPEN_SPLIT_RIGHT) : layout_add_tab(&a->layout, p);
    if (lr != TE_OK) {
        show_toast(a, split_pane ? "Too many panes in this tab" : "Too many tabs");
        if (p->tag >= 0) {
            plat_unwatch_fd(a->plat, p->tag);
        }
        pane_destroy(&p);
        return;
    }
    sidebar_blur(&a->sb);
    relayout(a);
    if (banner) {
        show_banner(a, p);
    }
    update_window_title(a);
}

static open_where sb_where(te_sb_open where)
{
    return where == TE_SB_OPEN_SPLIT_RIGHT ? OPEN_SPLIT_RIGHT : where == TE_SB_OPEN_SPLIT_DOWN ? OPEN_SPLIT_DOWN : OPEN_TAB;
}

static void host_sb_connect(void *user, const te_session *s, const te_session_eff *eff, te_sb_open where)
{
    open_session(user, s, eff, sb_where(where), false);
}

static void host_sb_connect_login(void *user, const te_session *s, const te_session_eff *eff, te_sb_open where)
{
    open_session(user, s, eff, sb_where(where), true);
}

/*
 * Open the focused pane's session again. SSH shares the existing login where
 * connection sharing is on, so the copy needs no second password; a plain
 * shell gets a new shell in the same directory.
 */
static void clone_pane(app *a, open_where where)
{
    te_pane *f = focus_pane(a);
    if (f == nullptr || f->sess == nullptr) {
        if (where == OPEN_TAB) {
            new_tab(a);
        } else {
            split(a, where == OPEN_SPLIT_RIGHT);
        }
        return;
    }
    if (f->sess->s.type == TE_SESS_SERIAL) {
        show_toast(a, "A serial port can't be opened twice");
        return;
    }
    /* Copy first: opening may change the focus, and the pane owns f->sess. */
    te_session s = f->sess->s;
    te_session_eff eff = f->sess->eff;
    open_session(a, &s, &eff, where, f->sess->felogin && a->cfg.felogin);
}

static void pane_note(te_pane *p, const char *msg)
{
    term_feed(p->term, (const uint8_t *)msg, strlen(msg));
}

/* Start a session's connection again. One that is still up is dropped first (a fresh
 * login, e.g. so a fixed-width pane takes the window's current width). */
static void reconnect_pane(app *a, te_pane *p)
{
    if (p == nullptr || p->sess == nullptr) {
        return;
    }
    if (!p->disconnected) {
        if (p->tag >= 0) {
            plat_unwatch_fd(a->plat, p->tag);   /* its end is ours, not a dropped connection */
            p->tag = -1;
        }
        p->disconnected = true;
        p->reconnect_tries = 0;
    }
    pane_note(p, "\r\n\x1b[2m[Reconnecting...]\x1b[0m\r\n");
    if (p->fixed_cols != 0 && p->view_cols >= 2 && p->view_cols != p->fixed_cols) {
        /* A fresh login: fixed width starts over at the width the pane has now. */
        p->fixed_cols = p->view_cols;
        sel_clear(&p->sel);
        (void)term_resize(p->term, p->fixed_cols, term_rows(p->term));
        p->col_off = 0;
    }
    const te_launch *l = &p->sess->launch;
    te_err rc = pane_respawn(p, &a->cfg, l->argc > 0 ? l->argv : nullptr, l->cwd[0] != '\0' ? l->cwd : nullptr);
    if (rc == TE_OK && watch_pty(a, p) != TE_OK) {
        p->tag = -1;
        rc = TE_ERR_PLATFORM;
    }
    if (rc != TE_OK) {
        char msg[160] = { 0 };
        (void)str_fmt(msg, sizeof msg, "\x1b[31m[Reconnect failed: %s. Press Enter to try again.]\x1b[0m\r\n",
                      te_strerror(rc));
        pane_note(p, msg);
        p->exited = true;
        p->reconnect_at_ms = 0;
        a->need_render = true;
        update_window_title(a);
        return;
    }
    p->disconnected = false;
    p->reconnect_at_ms = 0;
    p->started_ms = plat_ticks_ms();
    p->last_input_ms = p->started_ms;
    felogin_free(&p->felogin);
    if (p->sess->felogin && a->cfg.felogin) {
        /* Read the file again: it may have changed (or become unsafe) since. */
        te_felogin_cred cred = { 0 };
        te_session_eff eff = p->sess->eff;
        if (felogin_prepare(a, &p->sess->s, &eff, &cred) == FL_LOGIN) {
            felogin_begin(a, p, &cred);
        }
        felogin_cred_wipe(&cred);
    }
    a->need_render = true;
    update_window_title(a);
}

/* A session's connection ended with an error: offer (or schedule) a reconnect. */
static void on_disconnect(app *a, te_pane *p)
{
    uint64_t now = plat_ticks_ms();
    if (now - p->started_ms > STABLE_SESSION_MS) {
        p->reconnect_tries = 0;
    }
    if (p->tag >= 0) {
        plat_unwatch_fd(a->plat, p->tag);
        p->tag = -1;
    }
    p->disconnected = true;
    char msg[200] = { 0 };
    if (a->cfg.reconnect == TE_RECONNECT_AUTO) {
        uint32_t shift = p->reconnect_tries < 5 ? p->reconnect_tries : 5;
        uint64_t delay = (uint64_t)RECONNECT_MIN_MS << shift;
        if (delay > RECONNECT_MAX_MS) {
            delay = RECONNECT_MAX_MS;
        }
        p->reconnect_at_ms = now + delay;
        p->reconnect_tries++;
        (void)str_fmt(msg, sizeof msg,
                      "\r\n\x1b[33m[Connection lost (exit %d). Reconnecting in %u s: Enter to retry now, Esc to stop.]\x1b[0m\r\n",
                      p->status, (unsigned)(delay / 1000u));
    } else {
        p->reconnect_at_ms = 0;
        char close_key[48] = { 0 };
        bool bound = keymap_describe(&a->cfg.keys, TE_ACT_CLOSE_PANE, close_key, sizeof close_key) == TE_OK;
        (void)str_fmt(msg, sizeof msg,
                      "\r\n\x1b[33m[Connection lost (exit %d). Press Enter to reconnect%s%s%s.]\x1b[0m\r\n",
                      p->status, bound ? ", or " : "", close_key, bound ? " to close" : "");
    }
    pane_note(p, msg);
    a->need_render = true;
}

/* Keys for a pane whose connection dropped. Returns true if handled. */
static bool disconnected_key(app *a, te_pane *p, te_key key)
{
    if (!p->disconnected) {
        return false;
    }
    if (key == TE_KEY_ENTER) {
        p->reconnect_tries = 0;
        reconnect_pane(a, p);
    } else if (key == TE_KEY_ESCAPE && p->reconnect_at_ms != 0) {
        p->reconnect_at_ms = 0;
        pane_note(p, "\x1b[2m[Automatic reconnect stopped. Press Enter to reconnect.]\x1b[0m\r\n");
        a->need_render = true;
    }
    return true;   /* nothing else reaches a dead connection */
}

/* Keep-awake bytes for sessions the user has not typed into for a while.
 * Returns the milliseconds until the next one is due, or -1. */
/* Status dots in the sidebar: which saved sessions are open, and whether they are up. */
static void sidebar_live_sync(app *a)
{
    sidebar_live_begin(&a->sb);
    te_pane *all[MAX_PANES] = { 0 };
    size_t n = layout_all_panes(&a->layout, all, TE_ARRAY_LEN(all));
    for (size_t i = 0; i < n; i++) {
        const te_pane *p = all[i];
        if (p->sess == nullptr || (p->exited && p->status == 0 && !p->disconnected)) {
            continue;   /* ended normally: shown as closed */
        }
        bool down = p->disconnected || p->exited;
        sidebar_live_mark(&a->sb, p->sess->s.folder, p->sess->s.name, down ? TE_LIVE_DOWN : TE_LIVE_UP);
    }
}

/* The cursor's row reads like a pager prompt ("--More--"), where a key pages the output. */
static bool cursor_on_pager(const te_pane *p)
{
    uint16_t cx = 0;
    uint16_t cy = 0;
    term_cursor(p->term, &cx, &cy);
    const te_line *l = term_grid_line(p->term, cy);
    if (l == nullptr || l->cells == nullptr) {
        return false;
    }
    char text[512] = { 0 };
    te_textpos map[sizeof text] = { 0 };
    (void)linetext_append(l->cells, linetext_trimmed(l->cells, l->cols), 0, text, map, 0, sizeof text);
    return linetext_is_pager_prompt(text);
}

static int service_anti_idle(app *a, uint64_t now)
{
    if (a->cfg.anti_idle_len == 0) {
        return -1;
    }
    int timeout = -1;
    te_pane *all[MAX_PANES] = { 0 };
    size_t n = layout_all_panes(&a->layout, all, TE_ARRAY_LEN(all));
    for (size_t i = 0; i < n; i++) {
        te_pane *p = all[i];
        if (p->sess == nullptr || p->exited || p->disconnected) {
            continue;
        }
        int32_t secs = p->sess->eff.anti_idle == TE_ANTI_IDLE_INHERIT ? a->cfg.anti_idle : p->sess->eff.anti_idle;
        if (secs <= 0) {
            continue;
        }
        uint64_t last = TE_MAX(TE_MAX(p->last_input_ms, p->last_anti_ms), p->started_ms);
        uint64_t due = last + (uint64_t)secs * 1000u;
        if (now >= due) {
            /* Never type into a full-screen program (vim, less, top) or a device's
             * "--More--" pager: there the bytes could mean something. */
            if (!term_modes(p->term)->alt_screen && !cursor_on_pager(p)) {
                pane_queue(p, a->cfg.anti_idle_bytes, a->cfg.anti_idle_len);
            }
            p->last_anti_ms = now;
            due = now + (uint64_t)secs * 1000u;
        }
        uint64_t wait = due - now;
        int w = wait > (uint64_t)INT32_MAX ? INT32_MAX : (int)wait;
        timeout = timeout < 0 || w < timeout ? w : timeout;
    }
    return timeout;
}

static void send_break(app *a)
{
    te_pane *p = focus_pane(a);
    if (p == nullptr || p->exited) {
        return;
    }
    te_sess_type t = p->sess != nullptr ? p->sess->s.type : TE_SESS_LOCAL;
    if (t == TE_SESS_SERIAL || t == TE_SESS_TELNET) {
        pty_send_break(&p->pty);
        show_toast(a, "Break sent");
    } else if (t == TE_SESS_SSH) {
        show_toast(a, "SSH: press Enter, then type ~B to send a Break");
    } else {
        show_toast(a, "Break is for serial and Telnet sessions");
    }
}

/* ------------------------------------------------------------------------- */
/* File browser */

static void host_files_dialog(void *user, te_dialog_kind kind, int request)
{
    app *a = user;
    static char home[1024];   /* outlives the dialog, which may read it later */
    const char *def = a->download_dir;
    if (kind != TE_DIALOG_CHOOSE_FOLDER) {
        def = os_home_dir(home, sizeof home) == TE_OK ? home : nullptr;
    }
    plat_file_dialog(a->plat, kind, def, request);
}

static bool host_r_watch(void *user, te_proc_obj obj, int *tag)
{
    app *a = user;
#ifdef _WIN32
    return plat_watch_handle(a->plat, obj, tag) == TE_OK;
#else
    return plat_watch_fd(a->plat, obj, tag) == TE_OK;
#endif
}

static void host_r_unwatch(void *user, int tag)
{
    app *a = user;
    plat_unwatch_fd(a->plat, tag);
}

static void host_r_rearm(void *user, int tag)
{
    app *a = user;
    plat_fd_rearm(a->plat, tag);
}

static void host_r_changed(void *user)
{
    app *a = user;
    a->need_render = true;
}

static void host_r_prompt(void *user, te_remote *r, te_prompt_kind kind, const char *text)
{
    app *a = user;
    layout_sidebar(a);
    files_prompt(&a->sb.files, r, kind, text);
    a->need_render = true;
}

/* Extensions the desktop "open" handler would run rather than edit. A download
 * is named by the (untrusted) remote server, so we never hand one of these to the
 * default handler; the user must point [files] editor at a real editor first. */
static bool path_is_executable_type(const char *path)
{
    const char *slash = strrchr(path, '/');
    const char *base = slash != nullptr ? slash + 1 : path;
    const char *dot = strrchr(base, '.');
    if (dot == nullptr || dot[1] == '\0') {
        return false;
    }
    static const char *const ext[] = {
        "exe", "com", "bat", "cmd", "scr", "pif", "msi", "msp", "cpl", "hta", "jar",
        "js",  "jse", "vbs", "vbe", "wsf", "wsh", "ps1", "psm1", "lnk", "url", "reg",
        "inf", "scf", "msc", "sct", "desktop", "application", "appref-ms", "gadget",
        "dll", "so",  "dylib", "run",
        /* macOS: bundles, scripts and installers that open runs instead of editing */
        "app", "command", "tool", "terminal", "pkg", "mpkg", "workflow", "action", "scpt", "scptd",
        "applescript", "fileloc", "webloc", "inetloc", "prefpane", "kext", "plugin", "bundle", "osax",
    };
    for (size_t i = 0; i < TE_ARRAY_LEN(ext); i++) {
        if (strcasecmp(dot + 1, ext[i]) == 0) {
            return true;
        }
    }
    return false;
}

/* Open a downloaded copy in the user's editor (or the desktop default), without a shell. */
static void host_r_edit_open(void *user, const char *path)
{
    app *a = user;
    char buf[1024] = { 0 };
    const char *argv[10] = { 0 };
    size_t n = 0;
    if (a->cfg.editor[0] != '\0' && str_copy(buf, sizeof buf, a->cfg.editor) == TE_OK) {
        char *save = nullptr;
        for (char *tok = strtok_r(buf, " ", &save); tok != nullptr && n < 8; tok = strtok_r(nullptr, " ", &save)) {
            argv[n++] = tok;
        }
    }
    /* With no editor configured we fall back to the desktop "open" handler, which
     * would *execute* a program or script. Refuse rather than run a file the remote
     * side chose its name for (e.g. a disguised .exe/.desktop). */
    if (n == 0 && path_is_executable_type(path)) {
        show_toast(a, "Not opening an executable file; set [files] editor in config.ini to edit it");
        return;
    }
    if (n == 0) {
#ifdef __APPLE__
        argv[n++] = "open";
        argv[n++] = "-t";   /* always the default text editor: never launches the file */
#else
        argv[n++] = "xdg-open";
#endif
    }
    argv[n++] = path;
    argv[n] = nullptr;
    if (spawn_detached(argv) != TE_OK) {
        show_toast(a, "Could not start the editor; set [files] editor in config.ini");
    }
}

static te_remote *remote_for(const app *a, uint32_t pane_id)
{
    for (size_t i = 0; i < MAX_PANES; i++) {
        if (a->remotes[i].r != nullptr && a->remotes[i].pane_id == pane_id) {
            return a->remotes[i].r;
        }
    }
    return nullptr;
}

static void drop_remote(app *a, uint32_t pane_id)
{
    for (size_t i = 0; i < MAX_PANES; i++) {
        if (a->remotes[i].r != nullptr && a->remotes[i].pane_id == pane_id) {
            if (a->sb.files.remote == a->remotes[i].r) {
                files_set_remote(&a->sb.files, nullptr, false);
            }
            if (a->sb.files.prompt_remote == a->remotes[i].r) {
                a->sb.files.prompt_remote = nullptr;
            }
            remote_destroy(&a->remotes[i].r);
            a->remotes[i].pane_id = 0;
            a->remotes[i].last_cwd[0] = '\0';
        }
    }
}

/* Point the Files tab at the focused pane's connection, opening it on first use. */
static void update_files(app *a)
{
    if (!a->sb_ready) {
        return;
    }
    te_pane *p = focus_pane(a);
    bool ssh = p != nullptr && p->sess != nullptr && p->sess->s.type == TE_SESS_SSH && !p->disconnected;
    te_remote *r = ssh ? remote_for(a, p->id) : nullptr;
    bool showing = a->sb.visible && a->sb.tab == TE_SB_FILES;
    if (ssh && r == nullptr && showing) {
        size_t slot = MAX_PANES;
        for (size_t i = 0; i < MAX_PANES && slot == MAX_PANES; i++) {
            if (a->remotes[i].r == nullptr) slot = i;
        }
        char edit_dir[TE_PATH_MAX] = { 0 };
        if (a->edit_root[0] != '\0') {
            (void)str_fmt(edit_dir, sizeof edit_dir, "%s/%u", a->edit_root, (unsigned)p->id);
        }
        te_remote_opts ro = { .control_dir = a->control_dir, .edit_dir = edit_dir, .keepalive = a->cfg.keepalive };
        te_remote_host rh = {
            .user = a, .watch = host_r_watch, .unwatch = host_r_unwatch, .rearm = host_r_rearm,
            .changed = host_r_changed, .prompt = host_r_prompt, .toast = host_sb_toast, .edit_open = host_r_edit_open,
        };
        if (slot < MAX_PANES && remote_create(&a->remotes[slot].r, &p->sess->s, &p->sess->eff, &ro, &rh) == TE_OK) {
            a->remotes[slot].pane_id = p->id;
            a->remotes[slot].last_cwd[0] = '\0';
            r = a->remotes[slot].r;
            remote_connect(r);
        }
    }
    files_set_remote(&a->sb.files, r, ssh);
    /* Follow the remote shell's folder when it reports one (OSC 7). */
    if (r != nullptr && remote_state(r) == TE_RS_READY) {
        for (size_t i = 0; i < MAX_PANES; i++) {
            if (a->remotes[i].r == r) {
                const char *cwd = term_shell_cwd(p->term);
                files_note_cwd(&a->sb.files, cwd);
                if (cwd != nullptr && cwd[0] == '/' && strcmp(cwd, a->remotes[i].last_cwd) != 0) {
                    (void)str_copy(a->remotes[i].last_cwd, sizeof a->remotes[i].last_cwd, cwd);
                    files_follow(&a->sb.files, cwd);
                }
            }
        }
    }
}

static void apply_files_config(app *a)
{
    char dir[1024] = { 0 };
    if (launch_expand_home(a->cfg.download_dir, dir, sizeof dir) != TE_OK || !os_path_is_absolute(dir)) {
        (void)launch_expand_home("~/Downloads", dir, sizeof dir);
    }
    (void)str_copy(a->download_dir, sizeof a->download_dir, dir);
    if (mkdir(a->download_dir, 0755) != 0 && errno != EEXIST) {
        LOG_W("cannot create the download folder %s: %s", a->download_dir, strerror(errno));
    }
    if (a->sb_ready) {
        files_set_download_dir(&a->sb.files, a->download_dir);
        a->sb.files.follow = a->cfg.follow_terminal;   /* the toolbar toggle starts here */
    }
}

/* ------------------------------------------------------------------------- */
/* Clipboard and paste */

static void paste_now(app *a, te_pane *p, const char *text)
{
    size_t len = 0;
    char *buf = keys_prepare_paste(text, term_modes(p->term)->bracketed_paste, a->cfg.paste_sanitize, &len);
    if (buf != nullptr) {
        felogin_user_typed(a, p);
        term_view_reset(p->term);
        pane_queue(p, buf, len);
        TE_FREE(buf);
        note_input(a);
    }
}

/* Takes ownership of text. Multi-line pastes into a program without bracketed paste ask first. */
static void paste_text(app *a, char *text)
{
    te_pane *p = focus_pane(a);
    if (text == nullptr || p == nullptr) {
        TE_FREE(text);
        return;
    }
    size_t n = strlen(text);
    size_t newlines = 0;
    for (size_t i = 0; i < n; i++) {
        newlines += text[i] == '\n';
    }
    if (n > 0 && text[n - 1] == '\n' && newlines > 0) {
        newlines--;   /* a single trailing newline is the common copy artefact */
    }
    if (a->cfg.confirm_paste && !term_modes(p->term)->bracketed_paste && newlines > 0 && !p->exited) {
        TE_FREE(a->pending_paste);
        a->pending_paste = text;
        a->paste_pane_id = p->id;
        (void)str_fmt(a->modal, sizeof a->modal,
                      "Paste %zu lines? Each line runs as it arrives.   Enter: paste    Esc: cancel", newlines + 1);
        a->need_render = true;
        return;
    }
    paste_now(a, p, text);
    TE_FREE(text);
}

/* ------------------------------------------------------------------------- */
/* Snippets */

static bool snip_target(const te_pane *p)
{
    return p != nullptr && !p->exited && !p->disconnected;
}

static size_t snip_targets(app *a, te_snip_scope scope, te_pane **out, size_t max)
{
    te_pane *list[MAX_PANES] = { 0 };
    size_t n = 0;
    if (scope == TE_SNIP_TO_PANE) {
        list[0] = focus_pane(a);
        n = list[0] != nullptr ? 1 : 0;
    } else if (scope == TE_SNIP_TO_TAB) {
        te_tab *t = layout_active(&a->layout);
        n = t != nullptr ? layout_tab_panes(t, list, TE_ARRAY_LEN(list)) : 0;
    } else {
        n = layout_all_panes(&a->layout, list, TE_ARRAY_LEN(list));
    }
    size_t k = 0;
    for (size_t i = 0; i < n && k < max; i++) {
        if (snip_target(list[i])) {
            out[k++] = list[i];
        }
    }
    return k;
}

static size_t host_snip_count(void *user, te_snip_scope scope)
{
    te_pane *list[MAX_PANES] = { 0 };
    return snip_targets(user, scope, list, TE_ARRAY_LEN(list));
}

/* Lines go as one paste (bracketed when the program asked for it); Enter goes after it,
 * outside the brackets, so the last line runs. */
static size_t host_snip_send(void *user, const char *text, bool enter, te_snip_scope scope)
{
    app *a = user;
    te_pane *list[MAX_PANES] = { 0 };
    size_t n = snip_targets(a, scope, list, TE_ARRAY_LEN(list));
    for (size_t i = 0; i < n; i++) {
        paste_now(a, list[i], text);
        if (enter) {
            pane_queue(list[i], "\r", 1);
        }
    }
    a->need_render = true;
    return n;
}

static void modal_answer(app *a, bool yes)
{
    te_pane *p = pane_by_id(a, a->paste_pane_id);
    if (yes && a->pending_paste != nullptr && p != nullptr) {
        paste_now(a, p, a->pending_paste);
    }
    TE_FREE(a->pending_paste);
    a->modal[0] = '\0';
    a->need_render = true;
}

static void copy_selection(app *a, te_pane *p, bool clipboard)
{
    if (p == nullptr) {
        return;
    }
    size_t len = 0;
    char *text = sel_text(&p->sel, p->term, &len);
    if (text == nullptr) {
        if (clipboard) {
            show_toast(a, p->sel.active ? "Selection too large to copy" : "Nothing selected");
        }
        return;
    }
    if (clipboard) {
        plat_clipboard_set(a->plat, text);
        char msg[64] = { 0 };
        (void)str_fmt(msg, sizeof msg, "Copied %zu bytes", len);
        show_toast(a, msg);
    } else {
        plat_primary_set(a->plat, text);
    }
    TE_FREE(text);
}

/* ------------------------------------------------------------------------- */
/* Search */

static void search_follow(app *a, te_pane *p)
{
    te_search_match m = { 0 };
    if (search_current(p->search, &m)) {
        term_scroll_to_abs(p->term, m.row, false);
    }
    a->need_render = true;
}

static void search_toggle(app *a, te_pane *p)
{
    if (p == nullptr || p->search == nullptr) {
        show_toast(a, "Search unavailable");
        return;
    }
    if (!search_is_open(p->search)) {
        search_open(p->search);
        search_run(p->search, p->term);
    } else if (search_step(p->search, p->term, -1)) {
        search_follow(a, p);
    }
    a->need_render = true;
}

/* Keys while the search bar is open. Returns true if the key produces no text event. */
static bool search_key(app *a, te_pane *p, const te_event *ev)
{
    uint32_t mods = ev->key.mods;
    switch (ev->key.key) {
    case TE_KEY_ESCAPE:
        search_close(p->search);
        term_view_reset(p->term);
        a->need_render = true;
        return true;
    case TE_KEY_ENTER:
        if (search_step(p->search, p->term, (mods & TE_MOD_SHIFT) != 0 ? 1 : -1)) {
            search_follow(a, p);
        }
        return true;
    case TE_KEY_UP:
        if (search_step(p->search, p->term, -1)) {
            search_follow(a, p);
        }
        return true;
    case TE_KEY_DOWN:
        if (search_step(p->search, p->term, 1)) {
            search_follow(a, p);
        }
        return true;
    case TE_KEY_BACKSPACE:
        search_backspace(p->search, p->term);
        search_follow(a, p);
        return true;
    case TE_KEY_CHAR:
        if (keymap_lookup(&a->cfg.keys, ev->key.key, ev->key.cp, mods) == TE_ACT_SEARCH) {
            search_toggle(a, p);
            return true;
        }
        return (mods & (TE_MOD_CTRL | TE_MOD_ALT | TE_MOD_SUPER)) != 0;   /* plain keys arrive as text */
    default:
        return true;
    }
}

/* ------------------------------------------------------------------------- */
/* Configuration and themes */

static void apply_theme_to_panes(app *a)
{
    te_pane *all[MAX_PANES] = { 0 };
    size_t n = layout_all_panes(&a->layout, all, TE_ARRAY_LEN(all));
    for (size_t i = 0; i < n; i++) {
        term_set_theme(all[i]->term, &a->theme);
    }
    a->need_render = true;
}

/* Works out the opacity to draw with: the configured value, unless nothing on
 * this desktop can composite a translucent window (X11 without a compositor). */
static void update_opacity(app *a)
{
    float want = TE_CLAMP(a->cfg.opacity, 0.1f, 1.0f);
    bool available = want >= 1.0f || plat_transparency_available(a->plat);
    float old = a->opacity;
    a->opacity = available ? want : 1.0f;
    if (!available && old != 1.0f) {
        LOG_I("no compositor running: transparency off (opacity %.2f ignored)", (double)want);
    }
    a->need_render = true;
}

/* Windows: say so when [terminal] shell names a shell that is not installed. True if it did. */
static bool warn_missing_shell(app *a)
{
#ifdef _WIN32
    if (!pty_shell_found(a->cfg.shell)) {
        char msg[160] = { 0 };
        (void)str_fmt(msg, sizeof msg, "Shell '%.40s' not found: using PowerShell or cmd", a->cfg.shell);
        show_toast(a, msg);
        return true;
    }
#else
    (void)a;
#endif
    return false;
}

static void reload_config(app *a)
{
    te_config nc;
    config_defaults(&nc);
    if (config_load(&nc, a->cli.config_path) != TE_OK) {
        show_toast(a, "Config has errors: kept the previous settings");
        return;
    }
    te_theme th;
    if (theme_load(&th, nc.theme) != TE_OK) {
        theme_defaults(&th);
    }
    te_config old = a->cfg;
    bool font_changed = strcmp(old.font_family, nc.font_family) != 0 || old.font_size != nc.font_size ||
                        old.line_height != nc.line_height;
    a->cfg = nc;
    a->theme = th;
    if (nc.felogin && !old.felogin) {
        os_no_core_dumps();
    }
    apply_theme_to_panes(a);
    if (font_changed) {
        float old_pt = a->font_pt;
        if (old.font_size != nc.font_size) {
            a->font_pt = nc.font_size;
        }
        if (load_font(a) != TE_OK) {
            LOG_W("font '%s' could not be loaded; keeping the previous font", nc.font_family);
            (void)str_copy(a->cfg.font_family, sizeof a->cfg.font_family, old.font_family);
            a->cfg.line_height = old.line_height;
            a->font_pt = old_pt;
        } else if (load_ui_font(a) != TE_OK) {
            LOG_W("could not load the sidebar font; keeping the previous one");
        }
        reload_pane_fonts(a);
    }
    te_pane *all[MAX_PANES] = { 0 };
    size_t n = layout_all_panes(&a->layout, all, TE_ARRAY_LEN(all));
    for (size_t i = 0; i < n; i++) {
        pane_setup_highlight(all[i], &a->cfg);
    }
    update_opacity(a);
    plat_set_option_as_alt(a->plat, a->cfg.option_as_alt);
    apply_files_config(a);
    if (a->sb_ready) {
        sidebar_configure(&a->sb, a->cfg.sidebar_visible, a->cfg.sidebar_right, a->cfg.sidebar_width, false);
        sidebar_set_felogin(&a->sb, a->cfg.felogin);
        sidebar_set_keymap(&a->sb, &a->cfg.keys);
        sidebar_reload(&a->sb);
    }
    apply_size(a);
    if (!warn_missing_shell(a)) {
        show_toast(a, "Configuration reloaded");
    }
}

static void theme_next(app *a)
{
    static char names[TE_THEME_LIST_MAX][128];
    size_t n = theme_list(names, TE_THEME_LIST_MAX);
    if (n == 0) {
        show_toast(a, "No themes installed");
        return;
    }
    size_t next = 0;
    for (size_t i = 0; i < n; i++) {
        if (strcmp(names[i], a->theme.name) == 0) {
            next = (i + 1) % n;
            break;
        }
    }
    te_theme th;
    if (theme_load(&th, names[next]) != TE_OK) {
        show_toast(a, "Theme could not be loaded");
        return;
    }
    a->theme = th;
    (void)str_copy(a->cfg.theme, sizeof a->cfg.theme, names[next]);
    apply_theme_to_panes(a);
    char msg[160] = { 0 };
    (void)str_fmt(msg, sizeof msg, "Theme: %s", names[next]);
    show_toast(a, msg);
}

/* ------------------------------------------------------------------------- */
/* Actions (keyboard shortcuts) */

static void jump_prompt(app *a, te_pane *p, int dir)
{
    if (!term_shell_integration(p->term)) {
        show_toast(a, "Prompt jumping needs shell integration (OSC 133)");
        return;
    }
    uint64_t found = 0;
    uint64_t from = term_view_abs(p->term, 0);
    if (!term_find_prompt(p->term, from, dir, &found)) {
        if (dir > 0) {
            term_view_reset(p->term);
        }
        return;
    }
    if (dir > 0 && found >= term_abs_end(p->term) - term_rows(p->term)) {
        term_view_reset(p->term);
    } else {
        term_scroll_to_abs(p->term, found, true);
    }
}

static void tab_rename_begin(app *a, size_t idx);
static void tab_move(app *a, size_t from, size_t to);

/* Held with the left button, these drag a pane onto another to swap them. */
#ifdef __APPLE__
#define PANE_DRAG_MODS (TE_MOD_SUPER | TE_MOD_ALT)
#else
#define PANE_DRAG_MODS (TE_MOD_CTRL | TE_MOD_SHIFT | TE_MOD_ALT)
#endif

/* Pane p trades places with other (same tab); p keeps the focus in its new spot. */
static void swap_with(app *a, te_pane *p, te_pane *other)
{
    if (p == nullptr || other == nullptr || !layout_swap_panes(&a->layout, p, other)) {
        return;
    }
    layout_set_focus(&a->layout, p);
    relayout(a);
}
static void tab_ui_key(app *a, const te_event *ev, uint32_t kmods);
static void tab_ui_text(app *a, const char *utf8);
static void check_updates_now(app *a);

static void split_all_tabs(app *a);
static void revert_to_tabs(app *a, size_t idx);

static void do_action(app *a, te_action act)
{
    te_pane *p = focus_pane(a);
    if (p == nullptr) {
        return;
    }
    te_term *t = p->term;
    uint16_t page = term_rows(t) > 1 ? (uint16_t)(term_rows(t) - 1) : 1;
    switch (act) {
    case TE_ACT_COPY:             copy_selection(a, p, true); break;
    case TE_ACT_PASTE:            paste_text(a, plat_clipboard_get(a->plat)); break;
    case TE_ACT_PASTE_PRIMARY:    paste_text(a, plat_primary_get(a->plat)); break;
    case TE_ACT_ZOOM_IN:          zoom(a, 1.0f, false); break;
    case TE_ACT_ZOOM_OUT:         zoom(a, -1.0f, false); break;
    case TE_ACT_ZOOM_RESET:       zoom(a, 0.0f, true); break;
    case TE_ACT_SCROLL_PAGE_UP:   term_scroll_view(t, page); break;
    case TE_ACT_SCROLL_PAGE_DOWN: term_scroll_view(t, -(int)page); break;
    case TE_ACT_SCROLL_LINE_UP:   term_scroll_view(t, 1); break;
    case TE_ACT_SCROLL_LINE_DOWN: term_scroll_view(t, -1); break;
    case TE_ACT_SCROLL_TOP:
        term_scroll_view(t, (int)TE_MIN(term_scrollback_count(t), (uint32_t)INT32_MAX));
        break;
    case TE_ACT_SCROLL_BOTTOM:    term_view_reset(t); break;
    case TE_ACT_SEARCH:           search_toggle(a, p); break;
    case TE_ACT_HIGHLIGHT_CYCLE:
        show_toast(a, p->hl != nullptr ? hl_cycle(p->hl) : "Highlighting unavailable");
        break;
    case TE_ACT_RELOAD_CONFIG:    reload_config(a); break;
    case TE_ACT_PREV_PROMPT:      jump_prompt(a, p, -1); break;
    case TE_ACT_NEXT_PROMPT:      jump_prompt(a, p, 1); break;
    case TE_ACT_NEW_TAB:          new_tab(a); break;
    case TE_ACT_CLOSE_PANE:       close_pane(a, p); break;
    case TE_ACT_NEXT_TAB:         layout_cycle_tab(&a->layout, 1); update_window_title(a); break;
    case TE_ACT_PREV_TAB:         layout_cycle_tab(&a->layout, -1); update_window_title(a); break;
    case TE_ACT_GOTO_TAB_1: case TE_ACT_GOTO_TAB_2: case TE_ACT_GOTO_TAB_3:
    case TE_ACT_GOTO_TAB_4: case TE_ACT_GOTO_TAB_5: case TE_ACT_GOTO_TAB_6:
    case TE_ACT_GOTO_TAB_7: case TE_ACT_GOTO_TAB_8: case TE_ACT_GOTO_TAB_9:
        layout_select_tab(&a->layout, (size_t)(act - TE_ACT_GOTO_TAB_1));
        update_window_title(a);
        break;
    case TE_ACT_SPLIT_RIGHT:      split(a, true); break;
    case TE_ACT_SPLIT_DOWN:       split(a, false); break;
    case TE_ACT_CLONE_TAB:        clone_pane(a, OPEN_TAB); break;
    case TE_ACT_CLONE_SPLIT_RIGHT: clone_pane(a, OPEN_SPLIT_RIGHT); break;
    case TE_ACT_CLONE_SPLIT_DOWN: clone_pane(a, OPEN_SPLIT_DOWN); break;
    case TE_ACT_RENAME_TAB:       tab_rename_begin(a, a->layout.active); break;
    case TE_ACT_MOVE_TAB_LEFT:
        if (a->layout.active > 0) tab_move(a, a->layout.active, a->layout.active - 1);
        break;
    case TE_ACT_SWAP_NEXT_PANE:   swap_with(a, p, layout_swap_target(&a->layout, p, 1)); break;
    case TE_ACT_SWAP_PREV_PANE:   swap_with(a, p, layout_swap_target(&a->layout, p, -1)); break;
    case TE_ACT_MOVE_PANE_LEFT:   swap_with(a, p, layout_neighbor(&a->layout, p, -1, 0)); break;
    case TE_ACT_MOVE_PANE_RIGHT:  swap_with(a, p, layout_neighbor(&a->layout, p, 1, 0)); break;
    case TE_ACT_MOVE_PANE_UP:     swap_with(a, p, layout_neighbor(&a->layout, p, 0, -1)); break;
    case TE_ACT_MOVE_PANE_DOWN:   swap_with(a, p, layout_neighbor(&a->layout, p, 0, 1)); break;
    case TE_ACT_SPLIT_ALL_TABS:   split_all_tabs(a); break;
    case TE_ACT_REVERT_TO_TABS:   revert_to_tabs(a, a->layout.active); break;
    case TE_ACT_MOVE_TAB_RIGHT:
        if (a->layout.active + 1 < a->layout.ntabs) tab_move(a, a->layout.active, a->layout.active + 1);
        break;
    case TE_ACT_FOCUS_NEXT_PANE:  layout_cycle_focus(&a->layout, 1); update_window_title(a); break;
    case TE_ACT_FOCUS_PREV_PANE:  layout_cycle_focus(&a->layout, -1); update_window_title(a); break;
    case TE_ACT_RESIZE_LEFT:      if (layout_resize(&a->layout, -1, 0, RESIZE_STEP)) relayout(a); break;
    case TE_ACT_RESIZE_RIGHT:     if (layout_resize(&a->layout, 1, 0, RESIZE_STEP)) relayout(a); break;
    case TE_ACT_RESIZE_UP:        if (layout_resize(&a->layout, 0, -1, RESIZE_STEP)) relayout(a); break;
    case TE_ACT_RESIZE_DOWN:      if (layout_resize(&a->layout, 0, 1, RESIZE_STEP)) relayout(a); break;
    case TE_ACT_TOGGLE_ZOOM:      layout_toggle_zoom(&a->layout); relayout(a); break;
    case TE_ACT_THEME_NEXT:       theme_next(a); break;
    case TE_ACT_TOGGLE_SIDEBAR:   sidebar_toggle(&a->sb); break;
    case TE_ACT_SIDEBAR_SESSIONS: sidebar_show_tab(&a->sb, TE_SB_SESSIONS); break;
    case TE_ACT_SIDEBAR_FILES:    sidebar_show_tab(&a->sb, TE_SB_FILES); break;
    case TE_ACT_SIDEBAR_SNIPPETS: sidebar_show_tab(&a->sb, TE_SB_SNIPPETS); break;
    case TE_ACT_CHECK_UPDATES:    check_updates_now(a); break;
    case TE_ACT_QUICK_CONNECT:    layout_sidebar(a); sidebar_quick_connect(&a->sb); break;
    case TE_ACT_SEND_BREAK:       send_break(a); break;
    case TE_ACT_NONE:
    case TE_ACT_COUNT:
    default:
        break;
    }
    if (sidebar_take_layout_change(&a->sb)) {
        relayout(a);
    }
    a->need_render = true;
}

/* ------------------------------------------------------------------------- */
/* Keyboard */

static void on_key(app *a, const te_event *ev)
{
    te_pane *p = focus_pane(a);
    if (p == nullptr) {
        return;
    }
    te_keyev kev = !ev->key.down ? TE_KEYEV_RELEASE : (ev->key.repeat ? TE_KEYEV_REPEAT : TE_KEYEV_PRESS);
    if (kev == TE_KEYEV_RELEASE) {
        /* Releases only matter to programs that asked for them (kitty flag 2). */
        if ((term_modes(p->term)->kitty_flags & 2u) != 0 && a->pending_paste == nullptr &&
            !search_is_open(p->search) && !tabbar_captures(&a->tb)) {
            char buf[64] = { 0 };
            size_t n = keys_encode_ev(ev->key.key, ev->key.cp, ev->key.mods, kev, term_modes(p->term), buf, sizeof buf);
            if (n > 0) {
                pane_queue(p, buf, n);
            }
        }
        return;
    }
    a->suppress_text = false;
    if (ev->key.key == TE_KEY_NONE) {
        return;   /* a key FEterm doesn't map: only its text event (if any) counts */
    }
    if (a->pane_drag != nullptr) {
        if (ev->key.key == TE_KEY_ESCAPE) {
            a->pane_drag = nullptr;   /* Esc drops the pane where it was */
            a->pane_drop = nullptr;
            a->need_render = true;
            a->suppress_text = true;
            return;
        }
    }
    uint32_t kmods = ev->key.mods & (TE_MOD_SHIFT | TE_MOD_CTRL | TE_MOD_ALT | TE_MOD_SUPER);
    /* Printable keys without Ctrl/Alt arrive again as text; only those may produce text. */
    bool printable = ev->key.key == TE_KEY_CHAR && (kmods & (TE_MOD_CTRL | TE_MOD_ALT | TE_MOD_SUPER)) == 0;
    if (tabbar_captures(&a->tb)) {
        /* Tab menu, rename box or close question: nothing reaches the terminal. */
        tab_ui_key(a, ev, kmods);
        a->suppress_text = !printable || !a->tb.editing;
        return;
    }
    if (sidebar_captures(&a->sb)) {
        /* A menu or dialog is open: it gets everything (paste goes into the field). A dialog
         * is not a terminal, so the usual Ctrl+V and Shift+Insert paste there too. */
        te_action pa = keymap_lookup(&a->cfg.keys, ev->key.key, ev->key.cp, kmods);
        bool ctrl_v = ev->key.key == TE_KEY_CHAR && (ev->key.cp == 'v' || ev->key.cp == 'V') &&
                      (kmods & (TE_MOD_CTRL | TE_MOD_SUPER)) != 0 && (kmods & TE_MOD_ALT) == 0;
        bool shift_ins = ev->key.key == TE_KEY_INSERT && (kmods & (TE_MOD_CTRL | TE_MOD_ALT | TE_MOD_SUPER | TE_MOD_SHIFT)) == TE_MOD_SHIFT;
        if (a->sb.form.open && (ctrl_v || shift_ins)) {
            pa = TE_ACT_PASTE;
        }
        if (pa == TE_ACT_PASTE || pa == TE_ACT_PASTE_PRIMARY) {
            char *clip = pa == TE_ACT_PASTE ? plat_clipboard_get(a->plat) : plat_primary_get(a->plat);
            if (clip != nullptr) {
                (void)sidebar_text(&a->sb, clip);
                TE_FREE(clip);
            }
        } else {
            (void)sidebar_key(&a->sb, ev->key.key, ev->key.cp, ev->key.mods);
        }
        a->suppress_text = !printable;
        a->need_render = true;
        return;
    }
    if (sidebar_focused(&a->sb)) {
        te_action sa = keymap_lookup(&a->cfg.keys, ev->key.key, ev->key.cp, kmods);
        if (sa != TE_ACT_NONE) {
            do_action(a, sa);
            a->suppress_text = true;
            return;
        }
        if (sidebar_key(&a->sb, ev->key.key, ev->key.cp, ev->key.mods)) {
            a->suppress_text = !printable;
            a->need_render = true;
            if (sidebar_take_layout_change(&a->sb)) {
                relayout(a);
            }
            return;
        }
    }
    if (a->pending_paste != nullptr) {
        modal_answer(a, ev->key.key == TE_KEY_ENTER);
        a->suppress_text = true;
        return;
    }
    if (search_is_open(p->search)) {
        a->suppress_text = search_key(a, p, ev);
        return;
    }
    te_action act = keymap_lookup(&a->cfg.keys, ev->key.key, ev->key.cp, kmods);
    if (act != TE_ACT_NONE) {
        do_action(a, act);
        a->suppress_text = true;
        return;
    }
    if (disconnected_key(a, p, ev->key.key)) {
        a->suppress_text = true;
        return;
    }
    char buf[64] = { 0 };
    size_t n = keys_encode_ev(ev->key.key, ev->key.cp, ev->key.mods, kev, term_modes(p->term), buf, sizeof buf);
    if (n > 0) {
        felogin_user_typed(a, p);
        term_view_reset(p->term);
        pane_queue(p, buf, n);
        a->suppress_text = true;
        note_input(a);
    }
}

static void on_text(app *a, const te_event *ev)
{
    te_pane *p = focus_pane(a);
    if (a->suppress_text) {
        a->suppress_text = false;
        return;
    }
    if (tabbar_captures(&a->tb)) {
        tab_ui_text(a, ev->text.text);
        return;
    }
    if (sidebar_focused(&a->sb)) {
        if (sidebar_text(&a->sb, ev->text.text)) {
            a->need_render = true;
            return;
        }
    }
    if (a->pending_paste != nullptr || p == nullptr || p->disconnected) {
        return;
    }
    size_t n = strnlen(ev->text.text, sizeof ev->text.text);
    if (n == 0) {
        return;
    }
    if (search_is_open(p->search)) {
        search_append(p->search, p->term, ev->text.text);
        search_follow(a, p);
        return;
    }
    felogin_user_typed(a, p);
    term_view_reset(p->term);
    pane_queue(p, ev->text.text, n);
    note_input(a);
}

/* ------------------------------------------------------------------------- */
/* Mouse */

static bool pixel_to_cell(const app *a, const te_pane *p, float px, float py, uint16_t *col, uint16_t *row)
{
    const te_font_metrics *m = font_metrics(pane_font(a, p));
    float pad = (float)padding_px(a);
    float fx = (px - (float)p->x - pad) / (float)m->cell_w;
    float fy = (py - (float)p->y - pad) / (float)m->cell_h;
    if (!(fx >= 0.0f && fy >= 0.0f)) {
        return false;
    }
    fx += (float)p->col_off;   /* a fixed-width terminal scrolled sideways */
    if (fx >= (float)term_cols(p->term) || fy >= (float)term_rows(p->term)) {
        return false;
    }
    *col = (uint16_t)fx;
    *row = (uint16_t)fy;
    return true;
}

/* Like pixel_to_cell, but positions outside the pane snap to its edge. */
static void pixel_to_cell_clamped(const app *a, const te_pane *p, float px, float py, uint16_t *col, uint16_t *row)
{
    const te_font_metrics *m = font_metrics(pane_font(a, p));
    float pad = (float)padding_px(a);
    float fx = (px - (float)p->x - pad) / (float)m->cell_w + (float)p->col_off;
    float fy = (py - (float)p->y - pad) / (float)m->cell_h;
    *col = (uint16_t)TE_CLAMP(fx, 0.0f, (float)term_cols(p->term) - 1.0f);
    *row = (uint16_t)TE_CLAMP(fy, 0.0f, (float)term_rows(p->term) - 1.0f);
}

static void click_position(app *a, te_pane *p, uint16_t col, uint16_t row)
{
    const te_modes *m = term_modes(p->term);
    if (!a->cfg.click_to_position || p->exited || m->alt_screen || m->mouse != TE_MOUSE_NONE ||
        term_view_offset(p->term) != 0) {
        return;
    }
    uint16_t top = 0;
    uint16_t bottom = 0;
    click_input_block(p->term, &top, &bottom);
    int prompt_end = -1;
    const te_line *l = term_grid_line(p->term, top);
    if (p->hl != nullptr && l != nullptr && l->cells != nullptr && l->input_col == 0) {
        uint16_t n = l->cols < term_cols(p->term) ? l->cols : term_cols(p->term);
        prompt_end = hl_prompt_end(p->hl, l->cells, n);
    }
    te_click_opts co = { .emacs_keys = a->cfg.click_emacs_keys, .prompt_end = prompt_end };
    char buf[16384];
    size_t n = click_to_position(p->term, col, row, &co, buf, sizeof buf);
    if (n > 0) {
        pane_queue(p, buf, n);
        note_input(a);
    }
}

/* Mouse events go to the program when it asked for them, unless Shift is held. */
static bool reporting(const te_pane *p, uint32_t mods)
{
    return p != nullptr && term_modes(p->term)->mouse != TE_MOUSE_NONE && (mods & TE_MOD_SHIFT) == 0 && !p->exited;
}

/* The pane's scrollbar as drawn now. false: nothing to scroll (no history, or a
 * full-screen program on the alternate screen, which has none). */
static bool pane_scrollbar(const app *a, const te_pane *p, te_scrollbar *out)
{
    if (p == nullptr || p->term == nullptr || term_modes(p->term)->alt_screen) {
        return false;
    }
    const te_font_metrics *m = font_metrics(pane_font(a, p));
    bool active = a->sbar_drag == p || a->sbar_hover == p;
    return scrollbar_geom(term_scrollback_count(p->term), term_rows(p->term), term_view_offset(p->term), p->w, p->h,
                          (float)m->cell_h, a->scale, active, out);
}

/* Is (px, py) on p's scrollbar strip? A program reading the mouse (tmux, htop)
 * keeps the right edge unless the view is already scrolled back. */
static bool on_scrollbar(const app *a, const te_pane *p, float px, float py, uint32_t mods, te_scrollbar *out)
{
    if (!pane_scrollbar(a, p, out) || (reporting(p, mods) && term_view_offset(p->term) == 0)) {
        return false;
    }
    float lx = px - (float)p->x;
    float ly = py - (float)p->y;
    return lx >= out->hit_x && lx < (float)p->w && ly >= 0.0f && ly < (float)p->h;
}

/* Move p's view so the dragged thumb's top sits at ly - grab (pane-relative). */
static void scrollbar_drag_to(app *a, te_pane *p, float ly)
{
    te_scrollbar sb;
    if (!pane_scrollbar(a, p, &sb)) {
        a->sbar_drag = nullptr;   /* history gone (cleared, or vim started) */
        return;
    }
    uint32_t want = scrollbar_offset_at(&sb, term_scrollback_count(p->term), ly - a->sbar_grab);
    int64_t delta = (int64_t)want - (int64_t)term_view_offset(p->term);
    delta = TE_CLAMP(delta, (int64_t)-INT32_MAX, (int64_t)INT32_MAX);
    if (delta != 0) {
        term_scroll_view(p->term, (int)delta);
    }
    a->need_render = true;
}

static void report_mouse(app *a, te_pane *p, te_mouse_action act, int button, uint32_t mods, float px, float py)
{
    const te_modes *m = term_modes(p->term);
    if (!mouse_wants(m, act, a->buttons_held != 0)) {
        return;
    }
    uint16_t col = 0;
    uint16_t row = 0;
    pixel_to_cell_clamped(a, p, px, py, &col, &row);
    if (act == TE_MOUSE_MOVE && m->mouse_enc != TE_MOUSE_ENC_SGR_PIXELS && a->mouse_reported &&
        col == a->last_mouse_col && row == a->last_mouse_row) {
        return;   /* only report motion into a new cell */
    }
    float pad = (float)padding_px(a);
    uint32_t gx = (uint32_t)TE_CLAMP(px - (float)p->x - pad, 0.0f, 65535.0f);
    uint32_t gy = (uint32_t)TE_CLAMP(py - (float)p->y - pad, 0.0f, 65535.0f);
    char buf[64] = { 0 };
    size_t n = mouse_encode(m, act, button, mods, col, row, gx, gy, buf, sizeof buf);
    if (n > 0) {
        pane_queue(p, buf, n);
    }
    a->last_mouse_col = col;
    a->last_mouse_row = row;
    a->mouse_reported = true;
}

static te_selpos sel_pos(const te_pane *p, uint16_t col, uint16_t row)
{
    return (te_selpos){ .row = term_view_abs(p->term, row), .col = col };
}

static void update_hover(app *a, te_pane *p, float px, float py, uint32_t mods)
{
    uint16_t col = 0;
    uint16_t row = 0;
    bool want = p != nullptr && (mods & TE_MOD_LINK) != 0 && a->urls != nullptr &&
                pixel_to_cell(a, p, px, py, &col, &row);
    bool had = a->hover_valid;
    char prev[TE_MAX_URI + 1] = { 0 };
    if (had) {
        (void)str_copy(prev, sizeof prev, a->hover.uri);
    }
    a->hover_valid = want && url_at(a->urls, p->term, term_view_abs(p->term, row), col, &a->hover);
    a->hover_pane = a->hover_valid ? p : nullptr;
    /* Show the real destination before the click: an OSC 8 hyperlink can display
     * any text while pointing somewhere else, so the link text is not trustworthy. */
    if (a->hover_valid && strcmp(prev, a->hover.uri) != 0) {
        char msg[128] = { 0 };
        bool cut = strnlen(a->hover.uri, sizeof a->hover.uri) > 96;
        (void)str_fmt(msg, sizeof msg, "%.96s%s  —  " TE_MOD_LINK_NAME "+click to open", a->hover.uri, cut ? "..." : "");
        show_toast(a, msg);
    }
    te_pointer ptr = a->hover_valid ? TE_POINTER_HAND : TE_POINTER_TEXT;
    if (layout_divider_at(&a->layout, (int)px, (int)py, DIVIDER_SLOP) != nullptr || py < (float)tab_bar_height(a) ||
        a->sbar_hover != nullptr) {
        ptr = TE_POINTER_DEFAULT;
    }
    plat_set_pointer(a->plat, ptr);
    if (had || a->hover_valid) {
        a->need_render = true;
    }
}

static void open_link_at(app *a, te_pane *p, uint16_t col, uint16_t row)
{
    te_url_hit hit;
    if (a->urls == nullptr || !url_at(a->urls, p->term, term_view_abs(p->term, row), col, &hit)) {
        return;
    }
    char msg[96] = { 0 };
    if (url_open(hit.uri) == TE_OK) {
        (void)str_fmt(msg, sizeof msg, "Opening %.70s%s", hit.uri, strlen(hit.uri) > 70 ? "..." : "");
    } else {
        (void)str_copy(msg, sizeof msg, "Link not opened (unsupported scheme)");
    }
    show_toast(a, msg);
}

static int map_button(uint8_t sdl_button)
{
    switch (sdl_button) {
    case 1: return TE_MB_LEFT;
    case 2: return TE_MB_MIDDLE;
    case 3: return TE_MB_RIGHT;
    default: return -1;
    }
}

static te_chrome make_chrome(app *a)
{
    for (size_t i = 0; i < a->layout.ntabs; i++) {
        const te_tab *t = &a->layout.tabs[i];
        const char *title = t->name[0] != '\0' ? t->name : (t->focus != nullptr ? tab_label(t->focus) : "");
        a->tab_colors[i] = t->focus != nullptr && t->focus->sess != nullptr ? tag_color_rgb(t->focus->sess->eff.color) : 0;
        if (t->npanes > 1) {
            (void)str_fmt(a->tab_title_buf[i], sizeof a->tab_title_buf[i], "%s [%zu]", title, t->npanes);
        } else {
            (void)str_copy(a->tab_title_buf[i], sizeof a->tab_title_buf[i], title);
        }
        a->tab_titles[i] = a->tab_title_buf[i];
    }
    int ax = 0;
    int aw = 0;
    term_area(a, &ax, &aw);
    return (te_chrome){
        .win_w = a->width,
        .win_h = a->height,
        .tab_titles = a->tab_titles,
        .ntabs = a->layout.ntabs,
        .active_tab = a->layout.active,
        .tab_bar_h = tab_bar_height(a),
        .area_x = ax,
        .area_w = aw,
        .tab_colors = a->tab_colors,
        .edit_text = a->tb.editing && a->tb.edit_tab < a->layout.ntabs ? a->tb.edit.value : nullptr,
        .edit_tab = a->tb.edit_tab,
        .edit_cursor = a->tb.edit.cursor,
        .edit_all = a->tb.edit_all,
        .dragging = a->tb.dragging && a->tb.press_tab < a->layout.ntabs,
        .drag_tab = a->tb.press_tab,
        .bar_bg = a->theme.ansi[0],
        .bar_fg = a->theme.fg,
        .active_bg = a->theme.bg,
        .active_fg = a->theme.fg,
        .accent = a->theme.cursor,
        .divider = a->theme.selection_bg,
        .toast_fg = a->theme.selection_fg,
        .toast_bg = a->theme.selection_bg,
        .dim_bg = a->theme.bg,
        .scale = a->scale,
    };
}

/* ------------------------------------------------------------------------- */
/* Tab bar: right-click menu, rename in place, drag to reorder */

static te_painter ui_painter(app *a)
{
    te_painter p = { 0 };
    renderer_painter(a->ren, a->scale, &p);
    return p;
}

/* Saved sessions in the tab: the ones Reconnect starts again. */
static size_t tab_sessions(const app *a, size_t idx)
{
    te_pane *list[TE_MAX_PANES_PER_TAB] = { 0 };
    size_t n = idx < a->layout.ntabs ? layout_tab_panes(&a->layout.tabs[idx], list, TE_ARRAY_LEN(list)) : 0;
    size_t count = 0;
    for (size_t i = 0; i < n; i++) {
        count += list[i]->sess != nullptr ? 1u : 0u;
    }
    return count;
}

static void close_tab(app *a, size_t idx)
{
    if (idx >= a->layout.ntabs) {
        return;
    }
    te_pane *list[TE_MAX_PANES_PER_TAB] = { 0 };
    size_t n = layout_tab_panes(&a->layout.tabs[idx], list, TE_ARRAY_LEN(list));
    for (size_t i = 0; i < n && a->running; i++) {
        close_pane(a, list[i]);
    }
}

/* Close every tab but keep (right_only: only those after keep), highest index first
 * so the indices still to visit stay valid. */
static void close_tabs_except(app *a, size_t keep, bool right_only)
{
    for (size_t i = a->layout.ntabs; i-- > 0 && a->running;) {
        if (i == keep || (right_only && i < keep)) {
            continue;
        }
        close_tab(a, i);
    }
    update_window_title(a);
}

static void tab_rename_commit(app *a)
{
    if (!a->tb.editing) {
        return;
    }
    if (a->tb.edit_tab < a->layout.ntabs) {
        te_tab *t = &a->layout.tabs[a->tb.edit_tab];
        tabbar_edit_value(&a->tb, t->name, sizeof t->name);   /* "" restores the automatic title */
    }
    tabbar_edit_end(&a->tb);
    a->need_render = true;
}

static void tab_rename_begin(app *a, size_t idx)
{
    if (idx >= a->layout.ntabs) {
        return;
    }
    if (tab_bar_height(a) <= 0) {
        show_toast(a, "The tab bar is hidden (set tab_bar = always to rename a single tab)");
        return;
    }
    const te_tab *t = &a->layout.tabs[idx];
    const char *current = t->name[0] != '\0' ? t->name : (t->focus != nullptr ? tab_label(t->focus) : "");
    tabbar_edit_begin(&a->tb, idx, current);
    sidebar_blur(&a->sb);
    a->need_render = true;
}

static void tab_move(app *a, size_t from, size_t to)
{
    tab_rename_commit(a);
    layout_move_tab(&a->layout, from, to);
    a->need_render = true;
}

/* Split all tabs: every tab becomes a pane of one grid (see layout_tile_tabs). */
static void split_all_tabs(app *a)
{
    tab_rename_commit(a);
    size_t n = layout_tile_count(&a->layout);
    if (n == 0) {
        char msg[80] = { 0 };
        (void)str_fmt(msg, sizeof msg, "Too many panes for one tab (%d at most)", TE_MAX_PANES_PER_TAB);
        show_toast(a, a->layout.ntabs < 2 ? "There is only one tab" : msg);
        return;
    }
    int ax = 0;
    int aw = 0;
    term_area(a, &ax, &aw);
    int bar = tab_bar_height_for(a, 1);   /* the bar a single tab gets */
    uint16_t cols = 0;
    uint16_t rows = 0;
    grid_for_rect(a, a->font, aw, a->height - bar, &cols, &rows);
    if (layout_tile_tabs(&a->layout, layout_grid_rows(n, cols, rows)) != TE_OK) {
        show_toast(a, "Out of memory");
        return;
    }
    relayout(a);
    update_window_title(a);
}

/* Revert to tabs: the panes of tab idx go back to tabs of their own (see layout_untile_tab). */
static void revert_to_tabs(app *a, size_t idx)
{
    tab_rename_commit(a);
    te_err rc = layout_untile_tab(&a->layout, idx);
    if (rc == TE_ERR_RANGE) {
        show_toast(a, "Too many tabs");
        return;
    }
    if (rc != TE_OK) {
        show_toast(a, "This tab has no splits");
        return;
    }
    relayout(a);
    update_window_title(a);
}

static void open_tab_menu(app *a, size_t idx, float x, float y)
{
    if (idx >= a->layout.ntabs) {
        return;
    }
    tab_rename_commit(a);
    te_tabbar_menu_ctx ctx = {
        .tab = idx,
        .ntabs = a->layout.ntabs,
        .named = a->layout.tabs[idx].name[0] != '\0',
        .sessions = tab_sessions(a, idx),
        .can_tile = layout_tile_count(&a->layout) > 0,
        .can_untile = layout_untile_count(&a->layout, idx) >= 2,
        .keys = &a->cfg.keys,
    };
    te_menu_item items[TE_MENU_MAX_ITEMS] = { 0 };
    size_t n = tabbar_menu_items(&ctx, items, TE_ARRAY_LEN(items));
    te_painter p = ui_painter(a);
    menu_open(&a->tb.menu, items, n, x, y, (float)a->width, (float)a->height, &p);
    a->tb.menu_tab = idx;
    a->tb.menu_pane = 0;
    a->need_render = true;
}

static void open_close_tabs_question(app *a, size_t keep, bool right_only)
{
    size_t count = 0;
    for (size_t i = 0; i < a->layout.ntabs; i++) {
        if (i != keep && (!right_only || i > keep)) {
            count++;
        }
    }
    if (count == 0) {
        return;
    }
    char ok[24] = { 0 };
    (void)str_fmt(ok, sizeof ok, count == 1 ? "Close %zu tab" : "Close %zu tabs", count);
    form_init(&a->tb.confirm, right_only ? TE_TB_CONFIRM_RIGHT : TE_TB_CONFIRM_OTHERS, "Close tabs", ok);
    (void)str_fmt(a->tb.confirm.message, sizeof a->tb.confirm.message,
                  right_only ? "Close the %zu tab%s to the right? Their sessions end."
                             : "Close the %zu other tab%s? Their sessions end.",
                  count, count == 1 ? "" : "s");
    a->tb.confirm.danger = true;
    a->tb.confirm.focus = 1;   /* no fields: 0 is OK, 1 is Cancel, the safe default */
    a->tb.confirm_tab = keep;
    te_painter p = ui_painter(a);
    form_layout(&a->tb.confirm, &p, (float)a->width, (float)a->height);
    a->need_render = true;
}

/*
 * The window's close button, Cmd+Q or Alt+F4: quit straight away unless SSH,
 * Telnet or serial sessions are still connected; then ask first. Local shells
 * and ended sessions don't hold it up. A signal or OS shutdown never asks.
 */
static void request_quit(app *a, bool forced)
{
    const char *names[MAX_PANES] = { 0 };
    size_t n = 0;
    te_pane *all[MAX_PANES] = { 0 };
    size_t np = layout_all_panes(&a->layout, all, TE_ARRAY_LEN(all));
    for (size_t i = 0; i < np; i++) {
        const te_pane *p = all[i];
        if (p->sess != nullptr && p->sess->s.type != TE_SESS_LOCAL && !p->exited && !p->disconnected) {
            names[n++] = p->sess->s.name;
        }
    }
    if (forced || n == 0) {
        a->running = false;
        return;
    }
    if (a->tb.confirm.open) {
        return;   /* already asking (the close button sends two requests) */
    }
    menu_close(&a->tb.menu);
    tabbar_edit_end(&a->tb);
    char ok[24] = { 0 };
    (void)str_fmt(ok, sizeof ok, "Close %s", APP_DISPLAY_NAME);
    form_init(&a->tb.confirm, TE_TB_CONFIRM_QUIT, ok, ok);
    tabbar_quit_message(a->tb.confirm.message, sizeof a->tb.confirm.message, names, n);
    a->tb.confirm.danger = true;
    a->tb.confirm.focus = 1;   /* Cancel, the safe default */
    te_painter p = ui_painter(a);
    form_layout(&a->tb.confirm, &p, (float)a->width, (float)a->height);
    a->need_render = true;
}

/* ------------------------------------------------------------------------- */
/* Updates (Windows) */

static size_t connected_sessions(app *a)
{
    size_t n = 0;
    te_pane *all[MAX_PANES] = { 0 };
    size_t np = layout_all_panes(&a->layout, all, TE_ARRAY_LEN(all));
    for (size_t i = 0; i < np; i++) {
        const te_pane *p = all[i];
        n += p->sess != nullptr && p->sess->s.type != TE_SESS_LOCAL && !p->exited && !p->disconnected;
    }
    return n;
}

static void update_save_state(app *a)
{
    if (a->upd_state_path[0] != '\0' && update_state_save(a->upd_state_path, &a->upd_state) != TE_OK) {
        LOG_D("update: could not save %s", a->upd_state_path);
    }
}

static void update_offer(app *a)
{
    if (a->tb.confirm.open) {
        a->upd_offer_pending = true;   /* never replace a question already on screen */
        return;
    }
    char theirs[TE_UPD_VERSION_MAX] = { 0 };
    update_version_str(&a->upd_version, theirs, sizeof theirs);
    bool all = false;
    bool inst = updater_installed(&all);
    menu_close(&a->tb.menu);
    tabbar_edit_end(&a->tb);
    form_init(&a->tb.confirm, TE_TB_CONFIRM_UPDATE, "Update available", inst ? "Update now" : "Open download page");
    (void)str_fmt(a->tb.confirm.message, sizeof a->tb.confirm.message,
                  "%s %s is available (you have %s).\n%s", APP_DISPLAY_NAME, theirs, APP_VERSION,
                  inst ? "Update now downloads it from gitlab.com and checks it, then " APP_DISPLAY_NAME
                         " closes, installs it and opens again. Cancel asks again tomorrow."
                       : "This copy was not installed with the installer: get the new version from the release "
                         "page. Cancel asks again tomorrow.");
    (void)form_add(&a->tb.confirm, 1, TE_FIELD_CHECK, "Skip this version", nullptr);
    a->tb.confirm.focus = (int)a->tb.confirm.n;   /* the OK button */
    te_painter p = ui_painter(a);
    form_layout(&a->tb.confirm, &p, (float)a->width, (float)a->height);
    a->need_render = true;
}

static void update_install_now(app *a)
{
    if (updater_install(a->upd) == TE_OK) {
        LOG_I("update: installer started; closing");
        a->running = false;
    } else {
        show_toast(a, "Could not start the installer");
    }
}

static void update_ready(app *a)
{
    size_t n = connected_sessions(a);
    if (n == 0) {
        update_install_now(a);
        return;
    }
    if (a->tb.confirm.open) {
        a->upd_install_pending = true;
        return;
    }
    char theirs[TE_UPD_VERSION_MAX] = { 0 };
    update_version_str(&a->upd_version, theirs, sizeof theirs);
    menu_close(&a->tb.menu);
    tabbar_edit_end(&a->tb);
    form_init(&a->tb.confirm, TE_TB_CONFIRM_UPDATE_INSTALL, "Install update", "Install and restart");
    (void)str_fmt(a->tb.confirm.message, sizeof a->tb.confirm.message,
                  "%s %s is downloaded and checked. Installing closes %s and its %zu connected session%s; it opens "
                  "again when done.",
                  APP_DISPLAY_NAME, theirs, APP_DISPLAY_NAME, n, n == 1 ? "" : "s");
    a->tb.confirm.danger = true;
    a->tb.confirm.focus = 1;   /* Cancel, the safe default */
    te_painter p = ui_painter(a);
    form_layout(&a->tb.confirm, &p, (float)a->width, (float)a->height);
    a->need_render = true;
}

static void update_answer(app *a, te_form_result r)
{
    if (r != TE_FORM_SUBMIT && r != TE_FORM_CANCEL) {
        return;   /* the checkbox changed */
    }
    bool skip = form_checked(&a->tb.confirm, 1);
    a->tb.confirm.open = false;
    if (skip) {
        update_version_str(&a->upd_version, a->upd_state.skip, sizeof a->upd_state.skip);
        update_save_state(a);
        show_toast(a, "This version will not be offered again");
        return;
    }
    if (r != TE_FORM_SUBMIT) {
        return;
    }
    bool all = false;
    if (!updater_installed(&all)) {
        char url[160] = { 0 };
        if (update_page_url(&a->upd_version, url, sizeof url) == TE_OK && url_open(url) == TE_OK) {
            show_toast(a, "Opening the release page");
        } else {
            show_toast(a, "Could not open the release page");
        }
        return;
    }
    if (updater_start_download(a->upd, &a->upd_version)) {
        a->upd_downloading = true;
        show_toast(a, "Downloading the update...");
    }
}

static void check_updates_now(app *a)
{
    if (a->upd == nullptr) {
        show_toast(a, updater_supported() ? "Update check unavailable" : "Updates come from your package manager");
        return;
    }
    if (updater_start_check(a->upd)) {
        a->upd_manual = true;
        show_toast(a, "Checking for updates...");
    }
}

/* Start the daily check when due and act on finished jobs. Returns a wait in ms, or -1. */
static int service_update(app *a, uint64_t now)
{
    if (a->upd == nullptr) {
        return -1;
    }
    int timeout = -1;
    if (a->upd_due_ms != 0) {
        if (now >= a->upd_due_ms) {
            a->upd_due_ms = 0;
            if (a->cfg.check_updates && update_due(&a->upd_state, (int64_t)time(nullptr)) &&
                updater_start_check(a->upd)) {
                a->upd_manual = false;
            }
        } else {
            uint64_t wait = a->upd_due_ms - now;
            timeout = wait > 60000u ? 60000 : (int)wait;
        }
    }
    if (!a->tb.confirm.open && a->upd_offer_pending) {
        a->upd_offer_pending = false;
        update_offer(a);
    } else if (!a->tb.confirm.open && a->upd_install_pending) {
        a->upd_install_pending = false;
        update_ready(a);
    }
    te_version v = { 0 };
    char msg[200] = { 0 };
    char text[260] = { 0 };
    char ver[TE_UPD_VERSION_MAX] = { 0 };
    switch (updater_poll(a->upd, &v, msg, sizeof msg)) {
    case TE_UPD_BUSY:
        return timeout < 0 || timeout > 250 ? 250 : timeout;
    case TE_UPD_CURRENT:
        a->upd_state.last_check = (int64_t)time(nullptr);
        update_save_state(a);
        if (a->upd_manual) {
            (void)str_fmt(text, sizeof text, "%s %s is the latest version", APP_DISPLAY_NAME, APP_VERSION);
            show_toast(a, text);
        }
        break;
    case TE_UPD_AVAILABLE:
        a->upd_state.last_check = (int64_t)time(nullptr);
        update_save_state(a);
        a->upd_version = v;
        update_version_str(&v, ver, sizeof ver);
        if (a->upd_manual || strcmp(ver, a->upd_state.skip) != 0) {
            update_offer(a);
        }
        break;
    case TE_UPD_READY:
        a->upd_downloading = false;
        update_ready(a);
        break;
    case TE_UPD_FAILED:
        LOG_W("update: %s", msg);
        if (a->upd_manual || a->upd_downloading) {
            (void)str_fmt(text, sizeof text, "Update failed: %s", msg);
            show_toast(a, text);
        }
        a->upd_downloading = false;
        break;
    case TE_UPD_IDLE:
    default:
        break;
    }
    return timeout;
}

static void tab_confirm_result(app *a, te_form_result r)
{
    if (a->tb.confirm.purpose == TE_TB_CONFIRM_UPDATE) {
        update_answer(a, r);
        return;
    }
    if (a->tb.confirm.purpose == TE_TB_CONFIRM_UPDATE_INSTALL) {
        if (r == TE_FORM_SUBMIT) {
            a->tb.confirm.open = false;
            update_install_now(a);
        }
        return;
    }
    if (r != TE_FORM_SUBMIT) {
        return;   /* Cancel and Esc close the dialog themselves */
    }
    if (a->tb.confirm.purpose == TE_TB_CONFIRM_QUIT) {
        a->tb.confirm.open = false;
        a->running = false;
        return;
    }
    bool right_only = a->tb.confirm.purpose == TE_TB_CONFIRM_RIGHT;
    size_t keep = a->tb.confirm_tab;
    a->tb.confirm.open = false;
    if (keep < a->layout.ntabs) {
        close_tabs_except(a, keep, right_only);
    }
}

/* Right-click in a pane: move, swap, split, zoom or close it. */
static void open_pane_menu(app *a, te_pane *p, float x, float y)
{
    tab_rename_commit(a);
    layout_set_focus(&a->layout, p);
    const te_tab *t = layout_active(&a->layout);
    te_pane_menu_ctx ctx = {
        .left = layout_neighbor(&a->layout, p, -1, 0) != nullptr,
        .right = layout_neighbor(&a->layout, p, 1, 0) != nullptr,
        .up = layout_neighbor(&a->layout, p, 0, -1) != nullptr,
        .down = layout_neighbor(&a->layout, p, 0, 1) != nullptr,
        .others = t != nullptr && t->npanes > 1,
        .zoomed = t != nullptr && t->zoomed,
        .session = p->sess != nullptr,
        .ntabs = a->layout.ntabs,
        .can_tile = layout_tile_count(&a->layout) > 0,
        .can_untile = layout_untile_count(&a->layout, a->layout.active) >= 2,
        .keys = &a->cfg.keys,
    };
    te_menu_item items[TE_MENU_MAX_ITEMS] = { 0 };
    size_t n = tabbar_pane_menu_items(&ctx, items, TE_ARRAY_LEN(items));
    te_painter pt = ui_painter(a);
    menu_open(&a->tb.menu, items, n, x, y, (float)a->width, (float)a->height, &pt);
    a->tb.menu_pane = p->id;
    update_window_title(a);
    a->need_render = true;
}

static void run_pane_menu(app *a, int id)
{
    te_pane *p = pane_by_id(a, a->tb.menu_pane);
    a->tb.menu_pane = 0;
    if (p == nullptr) {
        return;   /* it closed while the menu was open */
    }
    layout_set_focus(&a->layout, p);
    switch (id) {
    case TE_PM_MOVE_LEFT:   swap_with(a, p, layout_neighbor(&a->layout, p, -1, 0)); break;
    case TE_PM_MOVE_RIGHT:  swap_with(a, p, layout_neighbor(&a->layout, p, 1, 0)); break;
    case TE_PM_MOVE_UP:     swap_with(a, p, layout_neighbor(&a->layout, p, 0, -1)); break;
    case TE_PM_MOVE_DOWN:   swap_with(a, p, layout_neighbor(&a->layout, p, 0, 1)); break;
    case TE_PM_SWAP_NEXT:   swap_with(a, p, layout_swap_target(&a->layout, p, 1)); break;
    case TE_PM_SWAP_PREV:   swap_with(a, p, layout_swap_target(&a->layout, p, -1)); break;
    case TE_PM_SPLIT_RIGHT: clone_pane(a, OPEN_SPLIT_RIGHT); break;
    case TE_PM_SPLIT_DOWN:  clone_pane(a, OPEN_SPLIT_DOWN); break;
    case TE_PM_SPLIT_ALL:   split_all_tabs(a); break;
    case TE_PM_REVERT_TABS: revert_to_tabs(a, a->layout.active); break;
    case TE_PM_ZOOM:        layout_toggle_zoom(&a->layout); relayout(a); break;
    case TE_PM_RECONNECT:   reconnect_pane(a, p); break;
    case TE_PM_CLOSE:       close_pane(a, p); break;
    default: break;
    }
    update_window_title(a);
    a->need_render = true;
}

static void run_tab_menu(app *a, int id)
{
    if (a->tb.menu_pane != 0) {
        run_pane_menu(a, id);
        return;
    }
    size_t idx = a->tb.menu_tab;
    if (idx >= a->layout.ntabs) {
        return;
    }
    switch (id) {
    case TE_TB_RENAME:      tab_rename_begin(a, idx); break;
    case TE_TB_RESET_NAME:  a->layout.tabs[idx].name[0] = '\0'; break;
    case TE_TB_SPLIT_RIGHT:
    case TE_TB_SPLIT_DOWN:
        layout_select_tab(&a->layout, idx);
        clone_pane(a, id == TE_TB_SPLIT_RIGHT ? OPEN_SPLIT_RIGHT : OPEN_SPLIT_DOWN);
        break;
    case TE_TB_SPLIT_ALL:   split_all_tabs(a); break;
    case TE_TB_REVERT_TABS: revert_to_tabs(a, idx); break;
    case TE_TB_DUPLICATE:
        layout_select_tab(&a->layout, idx);
        clone_pane(a, OPEN_TAB);
        break;
    case TE_TB_RECONNECT: {
        te_pane *list[TE_MAX_PANES_PER_TAB] = { 0 };
        size_t n = layout_tab_panes(&a->layout.tabs[idx], list, TE_ARRAY_LEN(list));
        for (size_t i = 0; i < n; i++) {
            reconnect_pane(a, list[i]);   /* does nothing for a plain shell */
        }
        break;
    }
    case TE_TB_MOVE_LEFT:   if (idx > 0) tab_move(a, idx, idx - 1); break;
    case TE_TB_MOVE_RIGHT:  if (idx + 1 < a->layout.ntabs) tab_move(a, idx, idx + 1); break;
    case TE_TB_CLOSE:       close_tab(a, idx); break;
    case TE_TB_CLOSE_OTHERS: open_close_tabs_question(a, idx, false); break;
    case TE_TB_CLOSE_RIGHT: open_close_tabs_question(a, idx, true); break;
    default: break;
    }
    update_window_title(a);
    a->need_render = true;
}

/* A key while the tab menu, the rename box or the close question is open. */
static void tab_ui_key(app *a, const te_event *ev, uint32_t kmods)
{
    if (a->tb.confirm.open) {
        tab_confirm_result(a, form_key(&a->tb.confirm, ev->key.key, ev->key.mods));
    } else if (a->tb.menu.open) {
        int id = menu_key(&a->tb.menu, ev->key.key);
        if (id > 0) {
            run_tab_menu(a, id);
        }
    } else if (a->tb.editing) {
        te_action pa = keymap_lookup(&a->cfg.keys, ev->key.key, ev->key.cp, kmods);
        if (pa == TE_ACT_PASTE || pa == TE_ACT_PASTE_PRIMARY) {
            char *clip = pa == TE_ACT_PASTE ? plat_clipboard_get(a->plat) : plat_primary_get(a->plat);
            if (clip != nullptr) {
                (void)tabbar_edit_text(&a->tb, clip);   /* too long, or only control characters: ignored */
                TE_FREE(clip);
            }
        } else {
            te_tb_edit r = tabbar_edit_key(&a->tb, ev->key.key, ev->key.mods);
            if (r == TE_TB_EDIT_SUBMIT) {
                tab_rename_commit(a);
            } else if (r == TE_TB_EDIT_CANCEL) {
                tabbar_edit_end(&a->tb);
            }
        }
    }
    a->need_render = true;
}

static void tab_ui_text(app *a, const char *utf8)
{
    if (a->tb.confirm.open) {
        tab_confirm_result(a, form_text(&a->tb.confirm, utf8));   /* Space ticks a checkbox */
        a->need_render = true;
        return;
    }
    if (a->tb.editing && !a->tb.menu.open && !a->tb.confirm.open) {
        (void)tabbar_edit_text(&a->tb, utf8);
        a->need_render = true;
    }
}

/* A mouse button while the tab menu, rename box or question is open. True: consumed. */
static bool tab_ui_button(app *a, const te_event *ev, int b)
{
    float x = ev->button.x;
    float y = ev->button.y;
    if (a->tb.confirm.open) {
        if (ev->button.down && b == TE_MB_LEFT) {
            te_painter p = ui_painter(a);
            form_layout(&a->tb.confirm, &p, (float)a->width, (float)a->height);
            tab_confirm_result(a, form_click(&a->tb.confirm, x, y, &p));
            a->need_render = true;
        }
        return true;   /* modal */
    }
    if (a->tb.menu.open) {
        if (ev->button.down) {
            te_painter p = ui_painter(a);
            int id = menu_click(&a->tb.menu, x, y, &p);
            if (id > 0) {
                run_tab_menu(a, id);
            }
            /* A click outside closes the menu and does nothing else. */
            a->need_render = true;
        }
        return true;
    }
    if (a->tb.editing && ev->button.down) {
        te_chrome c = make_chrome(a);
        float r[4] = { 0 };
        if (renderer_tab_rect(a->ren, &c, a->tb.edit_tab, r) && x >= r[0] && x < r[0] + r[2] && y >= r[1] &&
            y < r[1] + r[3]) {
            return true;   /* inside the box: keep editing */
        }
        tab_rename_commit(a);   /* a click elsewhere keeps the new name, then acts as usual */
    }
    return false;
}

/* Left button held on a tab: past a small threshold the tab follows the pointer. */
static void tab_drag(app *a, float x)
{
    te_chrome c = make_chrome(a);
    float r[4] = { 0 };
    if (a->tb.press_tab >= a->layout.ntabs || !renderer_tab_rect(a->ren, &c, 0, r)) {
        a->tb.pressed = false;
        a->tb.dragging = false;
        return;
    }
    if (!a->tb.dragging) {
        float thr = 4.0f * (a->scale > 0.0f ? a->scale : 1.0f);
        if (fabsf(x - a->tb.press_x) < thr) {
            return;
        }
        a->tb.dragging = true;
        tab_rename_commit(a);
    }
    size_t to = tabbar_drag_slot(a->tb.press_tab, x, (float)c.area_x, r[2], a->layout.ntabs);
    if (to != a->tb.press_tab) {
        layout_move_tab(&a->layout, a->tb.press_tab, to);
        a->tb.press_tab = to;
    }
    a->need_render = true;
}

/* The button that pastes the selection ([mouse] mouse_paste). */
static bool is_paste_button(const app *a, int b)
{
    switch (a->cfg.mouse_paste) {
    case TE_MOUSE_PASTE_MIDDLE: return b == TE_MB_MIDDLE;
    case TE_MOUSE_PASTE_RIGHT:  return b == TE_MB_RIGHT;
    case TE_MOUSE_PASTE_NONE:
    default:                    return false;
    }
}

static void on_button(app *a, const te_event *ev)
{
    int b = map_button(ev->button.button);
    uint32_t mods = ev->button.mods;
    if (b < 0) {
        return;
    }
    uint8_t bit = (uint8_t)(1u << (unsigned)b);
    int ix = (int)ev->button.x;
    int iy = (int)ev->button.y;

    /* The tab bar's menu, rename box and question come first: they float over everything. */
    if (tabbar_captures(&a->tb) && tab_ui_button(a, ev, b)) {
        return;
    }
    /* The sidebar first: its menus and dialogs, drags, resizing, or a click inside it. */
    bool sb_busy = sidebar_captures(&a->sb) || a->sb.pressed || a->sb.resizing;
    if (sb_busy || (ev->button.down && a->buttons_held == 0 &&
                    (sidebar_contains(&a->sb, ev->button.x, ev->button.y) ||
                     sidebar_on_edge(&a->sb, ev->button.x, ev->button.y)))) {
        int sbtn = b == TE_MB_LEFT ? 0 : (b == TE_MB_MIDDLE ? 1 : 2);
        if (ev->button.down && a->sb.form.open && is_paste_button(a, b) &&
            sidebar_paste_target(&a->sb, ev->button.x, ev->button.y)) {
            /* The paste button on a dialog's text field: the selection, else the clipboard. */
            char *clip = plat_primary_get(a->plat);
            if (clip == nullptr || clip[0] == '\0') {
                TE_FREE(clip);
                clip = plat_clipboard_get(a->plat);
            }
            if (clip != nullptr) {
                (void)sidebar_text(&a->sb, clip);
                TE_FREE(clip);
            }
            a->need_render = true;
            return;
        }
        (void)sidebar_button(&a->sb, ev->button.x, ev->button.y, sbtn, ev->button.down, ev->button.clicks,
                             ev->button.mods);
        if (sidebar_take_layout_change(&a->sb)) {
            relayout(a);
        }
        a->need_render = true;
        return;
    }
    if (ev->button.down) {
        sidebar_blur(&a->sb);   /* a click in the terminal gives it the keyboard back */
    }
    /* Releasing a tab ends its drag wherever the pointer is. */
    if (!ev->button.down && b == TE_MB_LEFT && a->tb.pressed) {
        a->tb.pressed = false;
        a->tb.dragging = false;
        a->need_render = true;
        return;
    }

    int area_x = 0;
    int area_w = 0;
    term_area(a, &area_x, &area_w);
    if (ev->button.down) {
        /* Tab bar: left selects (twice renames, held drags), middle closes,
         * right only opens the tab's menu. */
        if (iy < tab_bar_height(a) && ix >= area_x && ix < area_x + area_w) {
            te_chrome c = make_chrome(a);
            int ti = renderer_tab_at(a->ren, &c, ix, iy);
            if (ti >= 0) {
                size_t idx = (size_t)ti;
                if (b == TE_MB_RIGHT) {
                    open_tab_menu(a, idx, ev->button.x, ev->button.y);
                    return;
                }
                layout_select_tab(&a->layout, idx);
                if (b == TE_MB_MIDDLE) {
                    close_tab(a, idx);
                } else if (b == TE_MB_LEFT && ev->button.clicks >= 2) {
                    tab_rename_begin(a, idx);
                } else if (b == TE_MB_LEFT) {
                    a->tb.pressed = true;
                    a->tb.dragging = false;
                    a->tb.press_tab = idx;
                    a->tb.press_x = ev->button.x;
                }
                update_window_title(a);
                a->need_render = true;
            }
            return;
        }
        /* Divider: start a drag. */
        if (b == TE_MB_LEFT) {
            te_node *d = layout_divider_at(&a->layout, ix, iy, DIVIDER_SLOP);
            if (d != nullptr) {
                a->drag_split = d;
                return;
            }
        }
        te_pane *hit = layout_pane_at(&a->layout, ix, iy);
        if (hit != nullptr && hit != focus_pane(a)) {
            layout_set_focus(&a->layout, hit);
            update_window_title(a);
            a->need_render = true;
        }
        a->mouse_pane = hit;
        /* Pane drag: picks the pane up; releasing it over another swaps the two. */
        const te_tab *tab = layout_active(&a->layout);
        if (b == TE_MB_LEFT && hit != nullptr && tab != nullptr && tab->npanes > 1 &&
            (mods & (TE_MOD_SHIFT | TE_MOD_CTRL | TE_MOD_ALT | TE_MOD_SUPER)) == PANE_DRAG_MODS) {
            a->pane_drag = hit;
            a->pane_drop = hit;
            plat_set_pointer(a->plat, TE_POINTER_DEFAULT);
            a->need_render = true;
            return;
        }
        /* Scrollbar: grab the thumb where it was pressed, or jump the thumb's
         * middle to a press on the track; either way, dragging follows. */
        te_scrollbar sb;
        if (b == TE_MB_LEFT && hit != nullptr && on_scrollbar(a, hit, ev->button.x, ev->button.y, mods, &sb)) {
            float ly = ev->button.y - (float)hit->y;
            bool on_thumb = ly >= sb.top && ly < sb.top + sb.len;
            a->sbar_grab = on_thumb ? ly - sb.top : sb.len / 2.0f;
            a->sbar_drag = hit;
            scrollbar_drag_to(a, hit, ly);
            return;
        }
    }
    if (!ev->button.down && a->sbar_drag != nullptr && b == TE_MB_LEFT) {
        a->sbar_drag = nullptr;
        a->need_render = true;
        return;
    }
    if (a->pane_drag != nullptr) {
        if (!ev->button.down && b == TE_MB_LEFT) {
            te_pane *from = a->pane_drag;
            te_pane *to = layout_pane_at(&a->layout, ix, iy);
            a->pane_drag = nullptr;
            a->pane_drop = nullptr;
            if (to != nullptr && to != from) {
                swap_with(a, from, to);
            }
            a->need_render = true;
        }
        return;   /* other buttons do nothing mid-drag */
    }
    if (!ev->button.down && a->drag_split != nullptr && b == TE_MB_LEFT) {
        a->drag_split = nullptr;
        relayout(a);
        return;
    }
    te_pane *p = a->mouse_pane;
    if (p == nullptr) {
        return;
    }
    if (reporting(p, mods)) {
        if (ev->button.down) {
            a->buttons_held |= bit;
            report_mouse(a, p, TE_MOUSE_PRESS, b, mods, ev->button.x, ev->button.y);
        } else {
            a->buttons_held &= (uint8_t)~bit;
            report_mouse(a, p, TE_MOUSE_RELEASE, b, mods, ev->button.x, ev->button.y);
        }
        return;
    }
    if (!ev->button.down) {
        a->buttons_held &= (uint8_t)~bit;
    } else {
        a->buttons_held |= bit;
    }
    uint16_t col = 0;
    uint16_t row = 0;
    bool inside = pixel_to_cell(a, p, ev->button.x, ev->button.y, &col, &row);

    /* Right-click opens the pane menu, unless right pastes ([mouse] mouse_paste = right);
     * Shift+right-click always does (and gets past programs that use the mouse). */
    if (b == TE_MB_RIGHT && ev->button.down && (!is_paste_button(a, b) || (mods & TE_MOD_SHIFT) != 0)) {
        a->buttons_held &= (uint8_t)~bit;
        open_pane_menu(a, p, ev->button.x, ev->button.y);
        return;
    }
    if (is_paste_button(a, b)) {
        if (ev->button.down && inside) {
            paste_text(a, plat_primary_get(a->plat));
        }
        return;
    }
    if (b != TE_MB_LEFT) {
        return;
    }
    if (ev->button.down) {
        if (!inside) {
            return;
        }
        a->press_col = col;
        a->press_row = row;
        a->press_mods = mods;
        a->link_click = (mods & TE_MOD_LINK) != 0;
        a->press_valid = ev->button.clicks == 1 && mods == 0;
        a->sel_pending = false;
        if (a->link_click) {
            return;
        }
        if (ev->button.clicks >= 3) {
            sel_start(&p->sel, p->term, sel_pos(p, col, row), TE_SEL_LINE, a->cfg.word_chars);
        } else if (ev->button.clicks == 2) {
            sel_start(&p->sel, p->term, sel_pos(p, col, row), TE_SEL_WORD, a->cfg.word_chars);
        } else {
            sel_clear(&p->sel);
            a->sel_pending = true;   /* becomes a selection once the pointer moves */
        }
        a->need_render = true;
        return;
    }
    /* Release */
    if (a->link_click) {
        a->link_click = false;
        if (inside && col == a->press_col && row == a->press_row) {
            open_link_at(a, p, col, row);
        }
        return;
    }
    if (p->sel.dragging) {
        sel_finish(&p->sel);
        if (p->sel.active && a->cfg.copy_on_select) {
            copy_selection(a, p, false);
        }
    } else if (a->press_valid && inside && col == a->press_col && row == a->press_row) {
        click_position(a, p, col, row);
    }
    a->sel_pending = false;
    a->press_valid = false;
    a->need_render = true;
}

static void on_motion(app *a, const te_event *ev)
{
    uint32_t mods = ev->motion.mods;
    bool left = (ev->motion.buttons & 1u) != 0;
    if (a->tb.menu.open) {
        te_painter p = ui_painter(a);
        int old = a->tb.menu.hover;
        menu_motion(&a->tb.menu, ev->motion.x, ev->motion.y, &p);
        a->need_render = a->need_render || old != a->tb.menu.hover;
        return;
    }
    if (a->tb.confirm.open) {
        return;
    }
    if (a->pane_drag != nullptr) {
        if (!left) {
            a->pane_drag = nullptr;   /* the release happened where we did not see it */
            a->pane_drop = nullptr;
        } else {
            te_pane *over = layout_pane_at(&a->layout, (int)ev->motion.x, (int)ev->motion.y);
            if (over != nullptr && over != a->pane_drop) {
                a->pane_drop = over;
            }
        }
        a->need_render = true;
        return;
    }
    if (a->tb.pressed) {
        if (left) {
            tab_drag(a, ev->motion.x);
            return;
        }
        a->tb.pressed = false;   /* the release happened where we did not see it */
        a->tb.dragging = false;
        a->need_render = true;
    }
    if (sidebar_captures(&a->sb) || a->sb.pressed || a->sb.resizing) {
        (void)sidebar_motion(&a->sb, ev->motion.x, ev->motion.y, left);
        if (sidebar_take_layout_change(&a->sb)) {
            relayout(a);
        }
        a->need_render = true;
        return;
    }
    if (a->drag_split == nullptr && a->buttons_held == 0) {
        int old_hover = a->sb.hover;
        bool in = sidebar_motion(&a->sb, ev->motion.x, ev->motion.y, left);
        if (old_hover != a->sb.hover) {
            a->need_render = true;
        }
        if (in || sidebar_on_edge(&a->sb, ev->motion.x, ev->motion.y)) {
            plat_set_pointer(a->plat, TE_POINTER_DEFAULT);
            if (in) a->need_render = true;   /* toolbar hover */
            return;
        }
    }
    if (a->drag_split != nullptr) {
        layout_drag(a->drag_split, (int)ev->motion.x, (int)ev->motion.y);
        relayout(a);
        return;
    }
    if (a->sbar_drag != nullptr) {
        if (left) {
            scrollbar_drag_to(a, a->sbar_drag, ev->motion.y - (float)a->sbar_drag->y);
            return;
        }
        a->sbar_drag = nullptr;   /* the release happened where we did not see it */
        a->need_render = true;
    }
    te_pane *under = layout_pane_at(&a->layout, (int)ev->motion.x, (int)ev->motion.y);
    if (a->buttons_held == 0) {
        te_scrollbar sb;
        te_pane *sh = under != nullptr && on_scrollbar(a, under, ev->motion.x, ev->motion.y, mods, &sb) ? under : nullptr;
        if (sh != a->sbar_hover) {
            a->sbar_hover = sh;
            a->need_render = true;
        }
    }
    /* On the scrollbar: an arrow pointer and no link hover. */
    update_hover(a, a->sbar_hover != nullptr ? nullptr : under, ev->motion.x, ev->motion.y, mods);
    if (a->sbar_hover != nullptr) {
        return;
    }
    bool left_down = (ev->motion.buttons & 1u) != 0;
    te_pane *p = left_down || a->buttons_held != 0 ? a->mouse_pane : under;
    if (p == nullptr) {
        return;
    }
    if (reporting(p, mods)) {
        int b = TE_MB_NONE;
        for (int i = 0; i < 3; i++) {
            if ((a->buttons_held & (1u << (unsigned)i)) != 0) {
                b = i;
                break;
            }
        }
        report_mouse(a, p, TE_MOUSE_MOVE, b, mods, ev->motion.x, ev->motion.y);
        return;
    }
    if (!left_down || p != a->mouse_pane) {
        return;
    }
    uint16_t col = 0;
    uint16_t row = 0;
    pixel_to_cell_clamped(a, p, ev->motion.x, ev->motion.y, &col, &row);
    if (col != a->press_col || row != a->press_row) {
        a->press_valid = false;
    }
    /* Dragging past the top or bottom edge of the pane scrolls its history. */
    if (ev->motion.y < (float)p->y) {
        term_scroll_view(p->term, 1);
    } else if (ev->motion.y > (float)(p->y + p->h)) {
        term_scroll_view(p->term, -1);
    }
    if (a->sel_pending && (col != a->press_col || row != a->press_row)) {
        te_sel_mode mode = (a->press_mods & TE_MOD_ALT) != 0 ? TE_SEL_BLOCK : TE_SEL_STREAM;
        sel_start(&p->sel, p->term, sel_pos(p, a->press_col, a->press_row), mode, a->cfg.word_chars);
        a->sel_pending = false;
    }
    if (p->sel.dragging) {
        sel_update(&p->sel, p->term, sel_pos(p, col, row), a->cfg.word_chars);
        a->need_render = true;
    }
}

static void on_wheel(app *a, const te_event *ev)
{
    if (sidebar_wheel(&a->sb, ev->wheel.x, ev->wheel.y, ev->wheel.dy)) {
        a->need_render = true;
        return;
    }
    te_pane *p = layout_pane_at(&a->layout, (int)ev->wheel.x, (int)ev->wheel.y);
    if (p == nullptr) {
        return;
    }
    a->wheel_accum += ev->wheel.dy * 3.0f;
    int lines = (int)a->wheel_accum;
    if (lines == 0) {
        return;
    }
    a->wheel_accum -= (float)lines;
    const te_modes *m = term_modes(p->term);
    int count = lines > 0 ? lines : -lines;
    if (reporting(p, ev->wheel.mods)) {
        for (int i = 0; i < count && i < 10; i++) {
            report_mouse(a, p, TE_MOUSE_PRESS, lines > 0 ? TE_MB_WHEEL_UP : TE_MB_WHEEL_DOWN, ev->wheel.mods,
                         ev->wheel.x, ev->wheel.y);
        }
        return;
    }
    if (m->alt_screen) {
        /* Alternate scroll: turn the wheel into arrow keys for less, man, vim... */
        char buf[16] = { 0 };
        size_t n = keys_encode(lines > 0 ? TE_KEY_UP : TE_KEY_DOWN, 0, 0, m, buf, sizeof buf);
        for (int i = 0; i < count && i < 50; i++) {
            pane_queue(p, buf, n);
        }
        return;
    }
    term_scroll_view(p->term, lines);
    a->need_render = true;
}

static void on_focus(app *a, bool focused)
{
    a->focused = focused;
    te_pane *p = focus_pane(a);
    if (p != nullptr && term_modes(p->term)->focus_events && !p->exited) {
        pane_queue(p, focused ? "\x1b[I" : "\x1b[O", 3);
    }
    if (!focused) {
        a->buttons_held = 0;
        a->hover_valid = false;
        a->drag_split = nullptr;
        a->sb.pressed = false;     /* a release we will never see */
        a->sb.dragging = false;
        a->sb.resizing = false;
    }
    note_input(a);
}

static void handle_event(app *a, const te_event *ev)
{
    switch (ev->type) {
    case TE_EV_QUIT:         request_quit(a, ev->quit.forced); break;
    case TE_EV_RESIZE:       apply_size(a); break;
    case TE_EV_SCALE: {
        float s = plat_content_scale(a->plat);
        if (s != a->scale) {
            float old = a->scale;
            a->scale = s;
            if (load_font(a) != TE_OK) {
                a->scale = old;
            } else if (load_ui_font(a) != TE_OK) {
                LOG_W("could not reload the sidebar font for the new scale");
            }
            reload_pane_fonts(a);
            apply_size(a);
        }
        break;
    }
    case TE_EV_EXPOSE:       a->need_render = true; break;
    case TE_EV_FOCUS:        on_focus(a, ev->focus.focused); break;
    case TE_EV_KEY:          on_key(a, ev); break;
    case TE_EV_TEXT:         on_text(a, ev); break;
    case TE_EV_MOUSE_WHEEL:  on_wheel(a, ev); break;
    case TE_EV_MOUSE_BUTTON: on_button(a, ev); break;
    case TE_EV_MOUSE_MOTION: on_motion(a, ev); break;
    case TE_EV_MOUSE_LEAVE:
        if (a->sbar_hover != nullptr) {
            a->sbar_hover = nullptr;   /* hide a bar the pointer left through the window edge */
            a->need_render = true;
        }
        break;
    case TE_EV_DROP:
        if (ev->drop.path != nullptr) {
            te_pane *fp = focus_pane(a);
            if (fp != nullptr && fp->sess != nullptr && fp->sess->s.type == TE_SESS_SSH) {
                if (!(a->sb.visible && a->sb.tab == TE_SB_FILES)) {
                    sidebar_show_tab(&a->sb, TE_SB_FILES);
                    if (sidebar_take_layout_change(&a->sb)) relayout(a);
                }
                update_files(a);
                files_drop(&a->sb.files, ev->drop.path);
            } else {
                show_toast(a, "Drop files onto an SSH session to upload them");
            }
            a->need_render = true;
        }
        break;
    case TE_EV_DIALOG:
        files_dialog_result(&a->sb.files, ev->dialog.request, ev->dialog.paths, ev->dialog.n, ev->dialog.failed,
                            ev->dialog.error);
        a->need_render = true;
        break;
    case TE_EV_FD_READY:
        for (size_t i = 0; i < MAX_PANES; i++) {
            if (a->remotes[i].r != nullptr && remote_fd_ready(a->remotes[i].r, ev->fd.tag)) {
                a->need_render = true;
                return;
            }
        }
        if (ev->fd.tag == a->watch_tag && a->watch_tag >= 0) {
            if (watch_drain(&a->watch)) {
                a->reload_due_ms = plat_ticks_ms() + RELOAD_DEBOUNCE_MS;
            }
            plat_fd_rearm(a->plat, a->watch_tag);
        } else {
            te_pane *p = pane_by_tag(a, ev->fd.tag);
            if (p != nullptr) {
                p->fd_ready = true;
            }
        }
        break;
    case TE_EV_NONE:
    default:
        break;
    }
}

/* ------------------------------------------------------------------------- */
/* pty I/O for all panes */

static void service_panes(app *a)
{
    te_pane *all[MAX_PANES] = { 0 };
    size_t n = layout_all_panes(&a->layout, all, TE_ARRAY_LEN(all));
    for (size_t i = 0; i < n && a->running; i++) {
        te_pane *p = all[i];
        if (p->fd_ready) {
            p->fd_ready = false;
            bool alive = pane_read(p, a->cli.hold);
            if (alive) {
                plat_fd_rearm(a->plat, p->tag);
            } else if (p->sess != nullptr && p->status != 0 && a->cfg.reconnect != TE_RECONNECT_NEVER) {
                on_disconnect(a, p);   /* a session dropped: keep the pane and offer to reconnect */
                update_window_title(a);
            } else if (!a->cli.hold) {
                close_pane(a, p);   /* the shell exited (or the user logged out): its pane goes away */
                continue;
            } else {
                update_window_title(a);   /* --hold keeps the pane: mark it disconnected */
            }
            a->need_render = true;
        }
        pane_flush(p);
    }
}

/* ------------------------------------------------------------------------- */
/* Rendering */

static bool cursor_blinks(const app *a, const te_pane *p)
{
    uint8_t s = term_modes(p->term)->decscusr;
    if (s != 0) {
        return (s & 1u) != 0;   /* DECSCUSR odd values blink */
    }
    return a->cfg.cursor_blink && term_modes(p->term)->cursor_blink;
}

static int update_blink(app *a, uint64_t now)
{
    te_pane *p = focus_pane(a);
    if (p == nullptr || !a->focused || !cursor_blinks(a, p) || now - a->last_input_ms > BLINK_IDLE_MS) {
        if (!a->cursor_on) {
            a->cursor_on = true;
            a->need_render = true;
        }
        return -1;
    }
    uint64_t phase = (now - a->last_input_ms) / BLINK_MS;
    bool on = (phase & 1u) == 0;
    if (on != a->cursor_on) {
        a->cursor_on = on;
        a->need_render = true;
    }
    uint64_t next = (phase + 1u) * BLINK_MS + a->last_input_ms;
    return (int)(next > now ? next - now : 1);
}

static bool visible_dirty(const app *a, bool *holding, uint64_t now)
{
    te_pane *vis[TE_MAX_PANES_PER_TAB] = { 0 };
    size_t n = layout_visible_panes(&a->layout, vis, TE_ARRAY_LEN(vis));
    bool dirty = false;
    *holding = false;
    for (size_t i = 0; i < n; i++) {
        te_pane *p = vis[i];
        dirty = dirty || term_is_dirty(p->term) || p->bell_until_ms > now;
        if (term_modes(p->term)->sync_output) {
            if (p->sync_since_ms == 0) {
                p->sync_since_ms = now;
            }
            if (now - p->sync_since_ms < SYNC_TIMEOUT_MS) {
                *holding = true;   /* synchronized update in progress */
            }
        } else {
            p->sync_since_ms = 0;
        }
    }
    return dirty;
}

static void render_pane(app *a, te_pane *p, bool focused_pane, bool several, uint64_t now)
{
    /* A switch to or from the alternate screen invalidates the selection. */
    bool alt = term_modes(p->term)->alt_screen;
    if (alt != p->last_alt) {
        sel_clear(&p->sel);
        p->last_alt = alt;
    }
    sel_validate(&p->sel, p->term);
    const char *bar = nullptr;
    if (search_is_open(p->search)) {
        (void)str_fmt(p->bar, sizeof p->bar,
                      "Find: %s\xe2\x96\x8f   %s      Enter: older   Shift+Enter: newer   Esc: close",
                      search_query(p->search), search_status(p->search));
        bar = p->bar;
    }
    te_render_opts o = {
        .padding = padding_px(a),
        .opacity = a->opacity,
        .transparent_cells = a->cfg.transparent_cells,
        .cursor_shape = a->cfg.cursor_shape,
        .bold_is_bright = a->cfg.bold_is_bright,
        .cursor_text = a->theme.cursor_text,
        .hl = p->hl,
        .hl_alt_screen = a->cfg.hl_alt_screen,
        .toast_fg = a->theme.selection_fg,
        .toast_bg = a->theme.selection_bg,
        .sel = &p->sel,
        .sel_fg = a->theme.selection_fg,
        .sel_bg = a->theme.selection_bg,
        .search = search_is_open(p->search) ? p->search : nullptr,
        .search_fg = a->theme.search_fg,
        .search_bg = a->theme.search_bg,
        .search_cur_bg = a->theme.search_current_bg,
        .hover = a->hover_valid && a->hover_pane == p ? &a->hover : nullptr,
    };
    float bell = p->bell_until_ms > now ? (float)(p->bell_until_ms - now) / (float)BELL_MS : 0.0f;
    pane_follow_cursor(p);
    te_frame f = {
        .width = p->w,
        .height = p->h,
        .x = p->x,
        .y = p->y,
        .focused = a->focused && focused_pane,
        .cursor_on = a->cursor_on || !focused_pane,
        .bell = bell,
        .scale = a->scale,
        .bar = bar,
        .dim = several && !focused_pane ? a->cfg.inactive_dim : 0.0f,
        .animate_cursor = a->cfg.cursor_animate && focused_pane,
        .anim_key = p->id,
        .now_ms = now,
        .scrollbar_active = a->sbar_drag == p || a->sbar_hover == p,
        .shift_x = (int)p->col_off * font_metrics(pane_font(a, p))->cell_w,
        .font = p->font,
    };
    if (p->w > 0 && p->h > 0) {
        (void)renderer_draw(a->ren, p->term, &o, &f);
    }
    term_clear_dirty(p->term);
    if (bell > 0.0f) {
        a->need_render = true;
    }
    /* Auto-detection switched profile while drawing: redraw with the new rules. */
    if (p->hl != nullptr && hl_take_changed(p->hl)) {
        a->need_render = true;
        if (hl_mode(p->hl) == TE_HL_AUTO && hl_active_name(p->hl) != nullptr) {
            char msg[128] = { 0 };
            (void)str_fmt(msg, sizeof msg, "Highlighting: %s", hl_active_name(p->hl));
            show_toast(a, msg);
        }
    }
}

static void render(app *a, uint64_t now)
{
    a->need_render = false;
    renderer_begin(a->ren, a->width, a->height, a->theme.bg, a->opacity);
    te_pane *vis[TE_MAX_PANES_PER_TAB] = { 0 };
    size_t n = layout_visible_panes(&a->layout, vis, TE_ARRAY_LEN(vis));
    te_pane *focus = focus_pane(a);
    for (size_t i = 0; i < n; i++) {
        render_pane(a, vis[i], vis[i] == focus, n > 1, now);
    }
    int dividers[2 * TE_MAX_PANES_PER_TAB][4];
    te_chrome c = make_chrome(a);
    c.ndividers = layout_dividers(&a->layout, dividers, TE_ARRAY_LEN(dividers));
    c.dividers = (const int (*)[4])dividers;
    c.toast = now < a->toast_until_ms ? a->toast : nullptr;
    c.modal = a->pending_paste != nullptr ? a->modal : nullptr;
    renderer_chrome(a->ren, &c);
    bool tab_overlay = a->tb.menu.open || a->tb.confirm.open || a->pane_drag != nullptr;
    if (a->sb_ready || tab_overlay) {
        const te_theme *t = &a->theme;
        te_ui_colors uc = {
            .bg = ui_mix(t->bg, 0x000000, 0.18f),
            .bg_alt = ui_mix(t->bg, t->fg, 0.07f),
            .fg = t->fg,
            .muted = ui_mix(t->fg, t->bg, 0.45f),
            .accent = t->cursor,
            .sel_bg = t->selection_bg,
            .sel_fg = t->selection_fg,
            .hover = ui_mix(t->bg, t->fg, 0.12f),
            .border = ui_mix(t->bg, t->fg, 0.18f),
            .danger = t->ansi[1],
        };
        te_painter painter;
        renderer_painter(a->ren, a->scale, &painter);
        renderer_ui_begin(a->ren);
        if (a->sb_ready) {
            layout_sidebar(a);
            sidebar_live_sync(a);
            sidebar_draw(&a->sb, &painter, &uc);
        }
        /* A pane being dragged: dim it, and mark the pane it would swap with. */
        if (a->pane_drag != nullptr) {
            const te_pane *f = a->pane_drag;
            ui_rect(&painter, TE_LAYER_OVERLAY, (float)f->x, (float)f->y, (float)f->w, (float)f->h, 0x000000, 0.25f);
            const te_pane *d = a->pane_drop;
            if (d != nullptr && d != f) {
                ui_rect(&painter, TE_LAYER_OVERLAY, (float)d->x, (float)d->y, (float)d->w, (float)d->h, uc.accent,
                        0.15f);
                for (int k = 0; k < 2; k++) {   /* a 2-pixel accent outline */
                    ui_frame(&painter, TE_LAYER_OVERLAY, (float)(d->x + k), (float)(d->y + k), (float)(d->w - 2 * k),
                             (float)(d->h - 2 * k), uc.accent);
                }
            }
        }
        /* The tab bar's menu and question float over everything, the sidebar included. */
        menu_draw(&a->tb.menu, &painter, &uc);
        if (a->tb.confirm.open) {
            ui_rect(&painter, TE_LAYER_OVERLAY, 0.0f, 0.0f, (float)a->width, (float)a->height, 0x000000, 0.35f);
            form_layout(&a->tb.confirm, &painter, (float)a->width, (float)a->height);
            form_draw(&a->tb.confirm, &painter, &uc);
        }
        renderer_ui_end(a->ren);
    }
    if (renderer_end(a->ren) == TE_OK) {
        plat_swap(a->plat);
    }
    if (renderer_animating(a->ren)) {
        a->need_render = true;
    }
}

/* ------------------------------------------------------------------------- */
/* Main */

static void app_destroy(app *a)
{
    te_pane *all[MAX_PANES] = { 0 };
    size_t n = layout_all_panes(&a->layout, all, TE_ARRAY_LEN(all));
    for (size_t i = 0; i < n; i++) {
        if (a->plat != nullptr) {
            plat_unwatch_fd(a->plat, all[i]->tag);
        }
        drop_pane_font(a, all[i]);
        pane_destroy(&all[i]);
    }
    for (size_t i = 0; i < MAX_PANES; i++) {
        remote_destroy(&a->remotes[i].r);   /* before the platform goes: it unwatches */
    }
    layout_destroy(&a->layout);
    if (a->sb_ready) {
        sidebar_destroy(&a->sb);
        a->sb_ready = false;
    }
    updater_destroy(&a->upd);
    url_destroy(&a->urls);
    watch_destroy(&a->watch);
    TE_FREE(a->pending_paste);
    spawn_reap();
    renderer_destroy(&a->ren);
    font_destroy(&a->ui_font);
    font_destroy(&a->font);
    plat_destroy(&a->plat);
}

static int min_timeout(int cur, int cand)
{
    return (cur < 0 || cand < cur) ? cand : cur;
}

static void run(app *a)
{
    while (a->running) {
        uint64_t now = plat_ticks_ms();
        int timeout = update_blink(a, now);
        bool holding = false;
        bool want_render = visible_dirty(a, &holding, now) || a->need_render;
        if (want_render && holding) {
            timeout = min_timeout(timeout, (int)SYNC_TIMEOUT_MS / 4);   /* never spin while held */
        } else if (want_render) {
            timeout = 0;
        }
        te_pane *all[MAX_PANES] = { 0 };
        size_t np = layout_all_panes(&a->layout, all, TE_ARRAY_LEN(all));
        for (size_t i = 0; i < np; i++) {
            if (all[i]->wq_len > 0) {
                timeout = min_timeout(timeout, 10);
            }
        }
        if (a->reload_due_ms != 0) {
            if (now >= a->reload_due_ms) {
                a->reload_due_ms = 0;
                reload_config(a);
            } else {
                timeout = min_timeout(timeout, (int)(a->reload_due_ms - now));
            }
        }
        spawn_reap();
        int ut = service_update(a, now);
        if (ut >= 0) {
            timeout = min_timeout(timeout, ut);
        }
        int ai = service_anti_idle(a, now);
        if (ai >= 0) {
            timeout = min_timeout(timeout, ai);
        }
        int fl = service_felogin(a, now);
        if (fl >= 0) {
            timeout = min_timeout(timeout, fl);
        }
        for (size_t i = 0; i < np; i++) {
            te_pane *rp = all[i];
            if (rp->disconnected && rp->reconnect_at_ms != 0) {
                if (now >= rp->reconnect_at_ms) {
                    reconnect_pane(a, rp);
                } else {
                    timeout = min_timeout(timeout, (int)(rp->reconnect_at_ms - now));
                }
            }
        }
        if (a->toast_until_ms > now) {
            timeout = min_timeout(timeout, (int)(a->toast_until_ms - now) + 1);
        } else if (a->toast_until_ms != 0) {
            a->toast_until_ms = 0;
            a->need_render = true;
        }
        for (size_t i = 0; i < MAX_PANES; i++) {
            if (a->remotes[i].r != nullptr) {
                remote_service(a->remotes[i].r);
                if (remote_busy(a->remotes[i].r)) {
                    timeout = min_timeout(timeout, 10);
                }
            }
        }
        te_event ev = { 0 };
        if (plat_wait_event(a->plat, &ev, timeout)) {
            handle_event(a, &ev);
            plat_event_free(&ev);
            while (a->running && plat_wait_event(a->plat, &ev, 0)) {
                handle_event(a, &ev);
                plat_event_free(&ev);
            }
        }
        update_files(a);
        if (!a->running) {
            break;
        }
        service_panes(a);
        if (!a->running) {
            break;
        }
        now = plat_ticks_ms();
        bool dirty = visible_dirty(a, &holding, now);
        if (holding) {
            continue;   /* synchronized update in progress: hold the frame */
        }
        if (a->need_render || dirty) {
            render(a, now);
        }
    }
}

#ifdef __APPLE__
/*
 * Started from Finder or the Dock, an app gets "/" as its directory and no
 * locale. Shells then open in "/" and treat UTF-8 as bytes, so do what
 * Terminal.app does: start in the home folder and default to UTF-8.
 */
static void macos_launch_env(void)
{
    char cwd[16] = { 0 };
    const char *home = getenv("HOME");
    if (getcwd(cwd, sizeof cwd) != nullptr && strcmp(cwd, "/") == 0 && home != nullptr && home[0] == '/') {
        (void)chdir(home);
    }
    const char *lc_all = getenv("LC_ALL");
    const char *lc_ctype = getenv("LC_CTYPE");
    const char *lang = getenv("LANG");
    if ((lc_all == nullptr || lc_all[0] == '\0') && (lc_ctype == nullptr || lc_ctype[0] == '\0') &&
        (lang == nullptr || lang[0] == '\0')) {
        (void)setenv("LANG", "en_US.UTF-8", 0);
    }
}
#endif

int main(int argc, char **argv)
{
    os_harden_process();   /* drop the current dir from the DLL/exe search order (Windows) */
    paths_fix_dir_case();  /* Windows: %APPDATA%\feterm or \FeTerm from older releases becomes FEterm */
#ifndef _WIN32
    /* Helper modes: the built-in Telnet and serial clients run inside a pane
     * (on Windows they are feterm-helper.exe, a console program). */
    if (argc >= 2 && strcmp(argv[1], "--telnet-helper") == 0) {
        return telnet_helper_main(argc - 2, argv + 2);
    }
    if (argc >= 2 && strcmp(argv[1], "--serial-helper") == 0) {
        return serial_helper_main(argc - 2, argv + 2);
    }
#endif
#ifdef __APPLE__
    macos_launch_env();
#endif
    static app a;   /* large (sidebar state); zero-initialised */
#ifndef _WIN32
    a.watch.fd = -1;   /* the Windows watch is all nullptrs when unused */
#endif
    a.watch_tag = -1;
    tabbar_init(&a.tb);
    int rc = parse_cli(argc, argv, &a.cli);
    if (rc != 0) {
        return rc > 0 ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    te_log_set_level(a.cli.verbose ? TE_LOG_DEBUG : TE_LOG_INFO);
#ifdef SIGPIPE
    (void)signal(SIGPIPE, SIG_IGN);
#endif

    config_defaults(&a.cfg);
    if (config_load(&a.cfg, a.cli.config_path) != TE_OK && a.cli.config_path != nullptr) {
        return EXIT_FAILURE;
    }
    if (a.cfg.felogin) {
        os_no_core_dumps();   /* FeLogin holds passwords in memory for a moment */
    }
    if (theme_load(&a.theme, a.cfg.theme) != TE_OK) {
        theme_defaults(&a.theme);
    }
    layout_init(&a.layout, 2);

    int exit_code = EXIT_FAILURE;
    te_err err = TE_OK;
    te_platform_opts po = {
        .title = a.cli.title != nullptr ? a.cli.title : APP_DISPLAY_NAME,
        .app_id = a.cli.app_id,
        .width = 800,
        .height = 600,
    };
    err = plat_create(&a.plat, &po);
    if (err != TE_OK) {
        LOG_E("cannot open a window: %s", te_strerror(err));
        goto out;
    }
    a.opacity = 0.0f;   /* forces the first update_opacity() to report a fallback */
    update_opacity(&a);
    plat_set_option_as_alt(a.plat, a.cfg.option_as_alt);
    a.scale = plat_content_scale(a.plat);
    a.font_pt = a.cfg.font_size;
    a.layout.divider = (int)lroundf(2.0f * a.scale);
    err = load_font(&a);
    if (err != TE_OK) {
        LOG_E("cannot load font '%s': %s", a.cfg.font_family, te_strerror(err));
        goto out;
    }
    err = renderer_create(&a.ren, a.font);
    if (err != TE_OK) {
        LOG_E("cannot initialise the renderer: %s", te_strerror(err));
        goto out;
    }
    if (load_ui_font(&a) != TE_OK) {
        LOG_W("could not load the sidebar font; it will zoom with the terminal");
    }

    /* Sessions: the sidebar, this program's path (for the helpers) and a private
     * directory for SSH connection sharing. Each is optional. */
    if (launch_self_exe(a.self_exe, sizeof a.self_exe) != TE_OK) {
        a.self_exe[0] = '\0';
        LOG_W("cannot find this program's path: Telnet and serial sessions are unavailable");
    }
    if (launch_control_dir(a.control_dir, sizeof a.control_dir) != TE_OK) {
        a.control_dir[0] = '\0';
        LOG_D("no private runtime directory: SSH connection sharing disabled");
    }
    {
        char cfgdir[TE_PATH_MAX] = { 0 };
        char root[TE_PATH_MAX] = { 0 };
        bool have_root = paths_config_dir(cfgdir, sizeof cfgdir) == TE_OK &&
                         str_fmt(root, sizeof root, "%s/sessions", cfgdir) == TE_OK;
        te_sidebar_host sh = { .user = &a, .connect = host_sb_connect, .connect_login = host_sb_connect_login,
                               .toast = host_sb_toast, .copy = host_sb_copy };
        te_files_host fh = { .user = &a, .dialog = host_files_dialog, .toast = host_sb_toast, .copy = host_sb_copy };
        char sroot[TE_PATH_MAX] = { 0 };
        bool have_sroot = have_root && str_fmt(sroot, sizeof sroot, "%s/snippets", cfgdir) == TE_OK;
        te_snippets_host nh = { .user = &a, .send = host_snip_send, .count = host_snip_count, .toast = host_sb_toast,
                                .copy = host_sb_copy };
        sidebar_init(&a.sb, have_root ? root : nullptr, &sh, &fh, have_sroot ? sroot : nullptr, &nh);
        sidebar_configure(&a.sb, a.cfg.sidebar_visible, a.cfg.sidebar_right, a.cfg.sidebar_width, true);
        sidebar_set_felogin(&a.sb, a.cfg.felogin);
        sidebar_set_keymap(&a.sb, &a.cfg.keys);
        a.sb_ready = true;
    }
    apply_files_config(&a);
    /* Windows: the daily update check, 15 s after start so it never slows the first window. */
    if (updater_supported() && updater_create(&a.upd) == TE_OK) {
        char cfgdir[TE_PATH_MAX] = { 0 };
        if (paths_config_dir(cfgdir, sizeof cfgdir) == TE_OK &&
            str_fmt(a.upd_state_path, sizeof a.upd_state_path, "%s/update.ini", cfgdir) == TE_OK) {
            update_state_load(a.upd_state_path, &a.upd_state);
        } else {
            a.upd_state_path[0] = '\0';
        }
        a.upd_due_ms = plat_ticks_ms() + 15000u;
    }
#ifdef _WIN32
    {
        /* No runtime directory here: %LOCALAPPDATA%, which only this user can read. */
        char base[TE_PATH_MAX] = { 0 };
        char app_dir[TE_PATH_MAX] = { 0 };
        if (os_local_data_base(base, sizeof base) != TE_OK ||
            str_fmt(app_dir, sizeof app_dir, "%s/%s", base, APP_DIR_NAME) != TE_OK ||
            (mkdir(app_dir, 0700) != 0 && errno != EEXIST) ||
            str_fmt(a.edit_root, sizeof a.edit_root, "%s/edit", app_dir) != TE_OK ||
            (mkdir(a.edit_root, 0700) != 0 && errno != EEXIST)) {
            a.edit_root[0] = '\0';   /* no private folder: edit-locally is unavailable */
        }
    }
#else
    if (a.control_dir[0] != '\0' &&
        str_fmt(a.edit_root, sizeof a.edit_root, "%s/edit", a.control_dir) == TE_OK &&
        mkdir(a.edit_root, 0700) != 0 && errno != EEXIST) {
        a.edit_root[0] = '\0';   /* no private folder: edit-locally is unavailable */
    }
#endif

    const te_font_metrics *m = font_metrics(a.font);
    int pad = padding_px(&a);
    a.width = (int)a.cfg.cols * m->cell_w + 2 * pad;
    a.height = (int)a.cfg.rows * m->cell_h + 2 * pad;
    layout_sidebar(&a);
    a.width += (int)sidebar_width(&a.sb);   /* the terminal keeps its configured size */
    plat_set_size_px(a.plat, a.width, a.height);

    te_pane *first = spawn_pane(&a, a.cli.workdir, a.cli.exec_argv, OPEN_TAB);
    if (first == nullptr) {
        goto out;
    }

    if (layout_add_tab(&a.layout, first) != TE_OK) {
        pane_destroy(&first);
        goto out;
    }
    if (url_create(&a.urls) != TE_OK) {
        LOG_W("link detection unavailable");
    }
#ifdef _WIN32
    te_err wrc = watch_init(&a.watch, a.cli.config_path) == TE_OK
                     ? plat_watch_handle(a.plat, watch_handle(&a.watch), &a.watch_tag)
                     : TE_ERR_NOTFOUND;
    if (wrc != TE_OK && wrc != TE_ERR_NOTFOUND) {
#else
    if (watch_init(&a.watch, a.cli.config_path) == TE_OK &&
        plat_watch_fd(a.plat, a.watch.fd, &a.watch_tag) != TE_OK) {
#endif
        a.watch_tag = -1;
        watch_destroy(&a.watch);
    }

    plat_show(a.plat);
    a.running = true;
    a.focused = true;
    a.cursor_on = true;
    a.last_input_ms = plat_ticks_ms();
    apply_size(&a);
    if (a.cli.exec_argv == nullptr) {
        show_banner(&a, first);   /* sized already; not before a -e command's own output */
    }
    (void)warn_missing_shell(&a);
    run(&a);
    /* `-e cmd` passes the command's exit status on. */
    exit_code = a.exit_status;

out:
    app_destroy(&a);
    return exit_code;
}
