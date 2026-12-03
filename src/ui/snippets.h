/*
 * The Snippets tab: saved commands in a folder tree (stored by te_store under
 * <config dir>/snippets), sent to the focused pane, to every pane in the tab,
 * or to every pane in every tab.
 *
 * Like the other tabs it shares the sidebar's menu and dialog. A single click
 * only selects; double-click or Enter sends to the focused pane. Right-click
 * only ever opens a menu, sending to several panes asks first, and deleting
 * always asks. A snippet with {placeholders} asks for their values before it
 * is sent; the values are remembered until FeTerm closes.
 */
#ifndef TE_SNIPPETS_H
#define TE_SNIPPETS_H

#include <stdbool.h>
#include "common.h"
#include "platform/platform.h"
#include "sessions/store.h"
#include "ui/form.h"
#include "ui/menu.h"
#include "ui/paint.h"

#define TE_SNIPPETS_MENU_BASE 2000   /* menu ids and dialog purposes at or above this belong here */
#define TE_SNIP_MEMO_MAX      64     /* remembered placeholder values */
#define TE_SNIP_SEND_MAX      (2 * TE_SNIP_CMD_MAX + 2)

typedef enum { TE_SNIP_TO_PANE, TE_SNIP_TO_TAB, TE_SNIP_TO_ALL } te_snip_scope;

typedef struct te_snippets_host {
    void *user;
    /* Send text (lines separated by '\n') to the panes in scope; with enter, press Enter after
     * the last line. Returns how many panes got it. */
    size_t (*send)(void *user, const char *text, bool enter, te_snip_scope scope);
    /* Panes that would get a send in this scope. */
    size_t (*count)(void *user, te_snip_scope scope);
    void (*toast)(void *user, const char *msg);
    void (*copy)(void *user, const char *text);
} te_snippets_host;

typedef struct te_snippets {
    te_snippets_host host;
    te_menu      *menu;            /* the sidebar's */
    te_form      *form;
    te_store      store;
    bool          store_ok;

    /* Tree view */
    int          *vis;
    size_t        nvis, viscap;
    int           sel, hover;
    size_t        scroll;
    char          filter[96];
    char          sel_key[TE_SESS_FOLDER_MAX + TE_SESS_NAME_MAX + 4];

    /* Geometry (physical pixels) from snippets_layout. */
    float         x, y, w, h, cell_w, cell_h, scale, win_w, win_h;
    float         mouse_x, mouse_y;

    /* What a menu or dialog is about. */
    int           menu_node;
    char          form_folder[TE_SESS_FOLDER_MAX + 1];
    char          form_name[TE_SESS_NAME_MAX + 1];
    te_snippet    form_snip;       /* the snippet being sent or renamed */
    te_snip_scope scope;           /* where the pending send goes */
    char          vars[TE_SNIP_VARS_MAX][TE_SNIP_VAR_MAX + 1];
    size_t        nvars;
    char          pending[TE_SNIP_SEND_MAX];   /* expanded text waiting for "send to all" */

    /* Placeholder values typed this session. */
    char          memo_name[TE_SNIP_MEMO_MAX][TE_SNIP_VAR_MAX + 1];
    char          memo_value[TE_SNIP_MEMO_MAX][TE_SNIP_VALUE_MAX + 1];
    size_t        nmemo, memo_next;

    /* Folder list for the edit dialog's Folder choice. */
    char        (*folder_paths)[TE_SESS_FOLDER_MAX + 1];
    const char  **folder_choices;
    size_t        nfolders;
} te_snippets;

/* Loads the tree from root (nullptr: an empty, read-only tab). */
void snippets_init(te_snippets *sn, te_menu *menu, te_form *form, const char *root, const te_snippets_host *host);
void snippets_destroy(te_snippets *sn);
void snippets_reload(te_snippets *sn);
void snippets_layout(te_snippets *sn, const te_painter *p, float x, float y, float w, float h, float win_w, float win_h);

bool snippets_button(te_snippets *sn, float x, float y, int button, bool down, uint8_t clicks, uint32_t mods);
void snippets_motion(te_snippets *sn, float x, float y);
bool snippets_wheel(te_snippets *sn, float dy);
/* Returns false for Esc with an empty filter: the sidebar gives the keyboard back. */
bool snippets_key(te_snippets *sn, te_key key, uint32_t mods);
void snippets_text(te_snippets *sn, const char *utf8);
/* Select the first row if nothing is selected (the tab was just shown). */
void snippets_focus(te_snippets *sn);

/* Menu choices and dialog results routed here by the sidebar (ids >= TE_SNIPPETS_MENU_BASE). */
void snippets_menu(te_snippets *sn, int id);
void snippets_submit(te_snippets *sn);

/* Start sending node idx (asks for placeholders and confirmation as needed). Exposed for tests. */
void snippets_send(te_snippets *sn, int idx, te_snip_scope scope);
/* Rebuild the visible rows after a filter or tree change (exposed for tests). */
void snippets_rebuild(te_snippets *sn);

void snippets_draw(const te_snippets *sn, const te_painter *p, const te_ui_colors *c, bool focused);

#endif
