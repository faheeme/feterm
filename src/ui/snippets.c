#include "ui/snippets.h"

#include <string.h>
#include <strings.h>

#include "util/log.h"
#include "util/mem.h"
#include "util/str.h"

#define MAX_FOLDERS 512

/* Menu items */
enum {
    M_SEND = TE_SNIPPETS_MENU_BASE, M_SEND_TAB, M_SEND_ALL, M_COPY, M_EDIT, M_DUPLICATE, M_RENAME, M_DELETE,
    M_NEW, M_NEW_FOLDER, M_RENAME_FOLDER, M_DELETE_FOLDER, M_EXPAND_ALL, M_COLLAPSE_ALL, M_RELOAD,
};

/* Dialog purposes */
enum {
    F_NEW = TE_SNIPPETS_MENU_BASE, F_EDIT, F_RENAME, F_DELETE, F_FOLDER_NEW, F_FOLDER_RENAME, F_FOLDER_DELETE,
    F_VARS, F_CONFIRM_ALL,
};

/* Dialog fields (placeholder fields use FD_VAR + i) */
enum { FD_NAME = 1, FD_FOLDER, FD_DESC, FD_COMMAND, FD_ENTER, FD_VAR = 100 };

static const char NAME_RULES[] = "Name: 1-64 characters, none of / \\ : * ? \" < > |, not starting with '.' or '-'";

/* ------------------------------------------------------------------------- */
/* Geometry */

static float filter_h(const te_snippets *sn) { return sn->cell_h * 1.8f; }
static float toolbar_h(const te_snippets *sn) { return sn->cell_h * 1.8f; }
static float info_h(const te_snippets *sn) { return sn->cell_h * 2.6f; }
static float row_h(const te_snippets *sn) { return sn->cell_h * 1.4f; }
static float tree_top(const te_snippets *sn) { return sn->y + filter_h(sn); }
static float tree_bottom(const te_snippets *sn) { return sn->y + sn->h - toolbar_h(sn) - info_h(sn); }

static size_t rows_fit(const te_snippets *sn)
{
    float h = tree_bottom(sn) - tree_top(sn);
    return h > 0.0f && row_h(sn) > 0.0f ? (size_t)(h / row_h(sn)) : 0;
}

void snippets_layout(te_snippets *sn, const te_painter *p, float x, float y, float w, float h, float win_w, float win_h)
{
    sn->cell_w = p->cell_w > 0.0f ? p->cell_w : 8.0f;
    sn->cell_h = p->cell_h > 0.0f ? p->cell_h : 16.0f;
    sn->scale = p->scale > 0.0f ? p->scale : 1.0f;
    sn->x = x;
    sn->y = y;
    sn->w = w;
    sn->h = h;
    sn->win_w = win_w;
    sn->win_h = win_h;
}

static bool inside(const te_snippets *sn, float x, float y)
{
    return x >= sn->x && x < sn->x + sn->w && y >= sn->y && y < sn->y + sn->h;
}

static te_painter metrics(const te_snippets *sn)
{
    return (te_painter){ .cell_w = sn->cell_w, .cell_h = sn->cell_h, .scale = sn->scale };
}

static void relayout_form(te_snippets *sn)
{
    if (sn->form->open) {
        te_painter p = metrics(sn);
        form_layout(sn->form, &p, sn->win_w, sn->win_h);
    }
}

static void toast(const te_snippets *sn, const char *msg)
{
    if (sn->host.toast != nullptr) {
        sn->host.toast(sn->host.user, msg);
    }
}

/* ------------------------------------------------------------------------- */
/* Tree */

static const te_store_node *node(const te_snippets *sn, int i)
{
    return i >= 0 && (size_t)i < sn->store.len ? &sn->store.nodes[i] : nullptr;
}

static bool contains_ci(const char *hay, const char *needle)
{
    size_t n = strlen(needle);
    if (n == 0) {
        return true;
    }
    for (const char *h = hay; *h != '\0'; h++) {
        if (strncasecmp(h, needle, n) == 0) {
            return true;
        }
    }
    return false;
}

static void key_of(const te_snippets *sn, int i, char *out, size_t outsz)
{
    const te_store_node *n = node(sn, i);
    out[0] = '\0';
    if (n != nullptr) {
        (void)str_fmt(out, outsz, n->folder ? "D:%s" : "S:%s/%s", n->path, n->name);
    }
}

static int find_key(const te_snippets *sn, const char *key)
{
    char k[sizeof sn->sel_key] = { 0 };
    for (size_t i = 0; i < sn->store.len; i++) {
        key_of(sn, (int)i, k, sizeof k);
        if (strcmp(k, key) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static bool push_vis(te_snippets *sn, int idx)
{
    if (sn->nvis == sn->viscap) {
        size_t ncap = sn->viscap == 0 ? 64 : sn->viscap * 2;
        void *tmp = sn->vis;
        if (te_realloc_array(&tmp, sn->viscap, ncap, sizeof *sn->vis) != TE_OK) {
            return false;
        }
        sn->vis = tmp;
        sn->viscap = ncap;
    }
    sn->vis[sn->nvis++] = idx;
    return true;
}

static bool matches(const te_snippets *sn, const te_store_node *n)
{
    return contains_ci(n->name, sn->filter) || contains_ci(n->path, sn->filter) ||
           (n->snip != nullptr && (contains_ci(n->snip->description, sn->filter) ||
                                   contains_ci(n->snip->command, sn->filter)));
}

void snippets_rebuild(te_snippets *sn)
{
    sn->nvis = 0;
    size_t len = sn->store.len;
    if (sn->filter[0] == '\0') {
        int hide_below = -1;
        for (size_t i = 0; i < len; i++) {
            const te_store_node *n = &sn->store.nodes[i];
            if (hide_below >= 0 && (int)n->depth > hide_below) {
                continue;
            }
            hide_below = -1;
            if (!push_vis(sn, (int)i)) {
                break;
            }
            if (n->folder && !n->expanded) {
                hide_below = n->depth;
            }
        }
    } else if (len > 0) {
        bool *keep = te_calloc(len, sizeof *keep);
        if (keep != nullptr) {
            for (size_t i = 0; i < len; i++) {
                const te_store_node *n = &sn->store.nodes[i];
                if (n->folder || !matches(sn, n)) {
                    continue;
                }
                keep[i] = true;
                for (int p = n->parent; p >= 0 && (size_t)p < len; p = sn->store.nodes[p].parent) {
                    keep[p] = true;
                }
            }
            for (size_t i = 0; i < len; i++) {
                if (keep[i] && !push_vis(sn, (int)i)) {
                    break;
                }
            }
            TE_FREE(keep);
        }
    }
    sn->sel = sn->sel_key[0] != '\0' ? find_key(sn, sn->sel_key) : -1;
    size_t fit = rows_fit(sn);
    if (sn->nvis <= fit) {
        sn->scroll = 0;
    } else if (sn->scroll > sn->nvis - fit) {
        sn->scroll = sn->nvis - fit;
    }
}

static int vis_pos(const te_snippets *sn, int idx)
{
    for (size_t i = 0; i < sn->nvis; i++) {
        if (sn->vis[i] == idx) {
            return (int)i;
        }
    }
    return -1;
}

static void select_node(te_snippets *sn, int idx)
{
    sn->sel = idx;
    key_of(sn, idx, sn->sel_key, sizeof sn->sel_key);
    int pos = vis_pos(sn, idx);
    size_t fit = rows_fit(sn);
    if (pos >= 0 && fit > 0) {
        size_t p = (size_t)pos;
        if (p < sn->scroll) {
            sn->scroll = p;
        } else if (p >= sn->scroll + fit) {
            sn->scroll = p + 1 - fit;
        }
    }
}

static int node_at(const te_snippets *sn, float y)
{
    if (y < tree_top(sn) || y >= tree_bottom(sn) || row_h(sn) <= 0.0f) {
        return -1;
    }
    size_t row = (size_t)((y - tree_top(sn)) / row_h(sn)) + sn->scroll;
    return row < sn->nvis ? sn->vis[row] : -1;
}

static void toggle_folder(te_snippets *sn, int idx)
{
    if (idx >= 0 && (size_t)idx < sn->store.len && sn->store.nodes[idx].folder) {
        sn->store.nodes[idx].expanded = !sn->store.nodes[idx].expanded;
        snippets_rebuild(sn);
    }
}

static void rebuild_folder_choices(te_snippets *sn)
{
    TE_FREE(sn->folder_paths);
    TE_FREE(sn->folder_choices);
    sn->nfolders = 0;
    size_t count = 1;
    for (size_t i = 0; i < sn->store.len && count < MAX_FOLDERS; i++) {
        count += sn->store.nodes[i].folder;
    }
    sn->folder_paths = te_calloc(count, sizeof *sn->folder_paths);
    sn->folder_choices = te_calloc(count, sizeof *sn->folder_choices);
    if (sn->folder_paths == nullptr || sn->folder_choices == nullptr) {
        TE_FREE(sn->folder_paths);
        TE_FREE(sn->folder_choices);
        return;
    }
    (void)str_copy(sn->folder_paths[0], sizeof sn->folder_paths[0], "");
    sn->folder_choices[0] = "(top level)";
    sn->nfolders = 1;
    for (size_t i = 0; i < sn->store.len && sn->nfolders < count; i++) {
        if (sn->store.nodes[i].folder) {
            (void)str_copy(sn->folder_paths[sn->nfolders], sizeof sn->folder_paths[0], sn->store.nodes[i].path);
            sn->folder_choices[sn->nfolders] = sn->folder_paths[sn->nfolders];
            sn->nfolders++;
        }
    }
}

static size_t folder_choice_of(const te_snippets *sn, const char *path)
{
    for (size_t i = 0; i < sn->nfolders; i++) {
        if (strcmp(sn->folder_paths[i], path) == 0) {
            return i;
        }
    }
    return 0;
}

static void after_store_change(te_snippets *sn)
{
    rebuild_folder_choices(sn);
    snippets_rebuild(sn);
}

/* ------------------------------------------------------------------------- */
/* Lifecycle */

void snippets_init(te_snippets *sn, te_menu *menu, te_form *form, const char *root, const te_snippets_host *host)
{
    memset(sn, 0, sizeof *sn);
    if (host != nullptr) {
        sn->host = *host;
    }
    sn->menu = menu;
    sn->form = form;
    sn->sel = -1;
    sn->hover = -1;
    sn->menu_node = -1;
    sn->cell_w = 8.0f;
    sn->cell_h = 16.0f;
    sn->scale = 1.0f;
    sn->store_ok = root != nullptr && store_open_kind(&sn->store, root, TE_STORE_SNIPPETS) == TE_OK;
    if (!sn->store_ok) {
        if (root != nullptr) {
            LOG_W("snippets folder unavailable; the Snippets tab is read-only and empty");
        }
        memset(&sn->store, 0, sizeof sn->store);
        sn->store.kind = TE_STORE_SNIPPETS;
    }
    after_store_change(sn);
}

void snippets_destroy(te_snippets *sn)
{
    store_close(&sn->store);
    TE_FREE(sn->vis);
    sn->nvis = 0;
    sn->viscap = 0;
    TE_FREE(sn->folder_paths);
    TE_FREE(sn->folder_choices);
    sn->nfolders = 0;
    explicit_bzero(sn->memo_value, sizeof sn->memo_value);
    explicit_bzero(sn->pending, sizeof sn->pending);
}

void snippets_reload(te_snippets *sn)
{
    if (sn->store_ok && store_reload(&sn->store) == TE_OK) {
        after_store_change(sn);
    }
}

void snippets_focus(te_snippets *sn)
{
    if (sn->sel < 0 && sn->nvis > 0) {
        select_node(sn, sn->vis[0]);
    }
}

/* ------------------------------------------------------------------------- */
/* Sending */

static const char *memo_get(const te_snippets *sn, const char *name)
{
    for (size_t i = 0; i < sn->nmemo; i++) {
        if (strcmp(sn->memo_name[i], name) == 0) {
            return sn->memo_value[i];
        }
    }
    return "";
}

static void memo_put(te_snippets *sn, const char *name, const char *value)
{
    for (size_t i = 0; i < sn->nmemo; i++) {
        if (strcmp(sn->memo_name[i], name) == 0) {
            (void)str_copy(sn->memo_value[i], sizeof sn->memo_value[i], value);
            return;
        }
    }
    size_t slot = sn->nmemo < TE_SNIP_MEMO_MAX ? sn->nmemo++ : sn->memo_next++ % TE_SNIP_MEMO_MAX;
    (void)str_copy(sn->memo_name[slot], sizeof sn->memo_name[slot], name);
    (void)str_copy(sn->memo_value[slot], sizeof sn->memo_value[slot], value);
}

static const char *scope_text(te_snip_scope s)
{
    return s == TE_SNIP_TO_ALL ? "every pane in every tab" : "every pane in this tab";
}

static void deliver(te_snippets *sn, const char *text)
{
    if (sn->host.send == nullptr) {
        return;
    }
    size_t n = sn->host.send(sn->host.user, text, sn->form_snip.enter, sn->scope);
    char msg[160] = { 0 };
    if (n == 0) {
        (void)str_copy(msg, sizeof msg, "No open terminal to send to");
    } else if (sn->scope == TE_SNIP_TO_PANE) {
        (void)str_fmt(msg, sizeof msg, "Sent %s", sn->form_snip.name);
    } else {
        (void)str_fmt(msg, sizeof msg, "Sent %s to %zu pane%s", sn->form_snip.name, n, n == 1 ? "" : "s");
    }
    toast(sn, msg);
}

/* Text is ready: send it, or ask first when it goes to several panes. */
static void send_or_confirm(te_snippets *sn, const char *text)
{
    size_t panes = sn->host.count != nullptr ? sn->host.count(sn->host.user, sn->scope) : 0;
    if (sn->scope == TE_SNIP_TO_PANE || panes <= 1) {
        deliver(sn, text);
        return;
    }
    if (str_copy(sn->pending, sizeof sn->pending, text) != TE_OK) {
        toast(sn, "Snippet too long to send");
        return;
    }
    char first[80] = { 0 };
    snippet_first_line(text, first, sizeof first);
    form_init(sn->form, F_CONFIRM_ALL, "Send to several panes", "Send");
    (void)str_fmt(sn->form->message, sizeof sn->form->message, "Send \"%s\" to %s (%zu panes)?\n%s%s", sn->form_snip.name,
                  scope_text(sn->scope), panes, first, strchr(text, '\n') != nullptr ? " ..." : "");
    sn->form->danger = true;
    sn->form->focus = 1;   /* Cancel is the safe default */
}

void snippets_send(te_snippets *sn, int idx, te_snip_scope scope)
{
    const te_store_node *n = node(sn, idx);
    if (n == nullptr || n->folder || n->snip == nullptr) {
        return;
    }
    if (!snippet_command_valid(n->snip->command)) {
        toast(sn, "This snippet has no valid command; edit it first");
        return;
    }
    sn->form_snip = *n->snip;
    sn->scope = scope;
    sn->nvars = snippet_vars(sn->form_snip.command, sn->vars, TE_SNIP_VARS_MAX);
    if (sn->nvars == 0) {
        char text[TE_SNIP_SEND_MAX] = { 0 };
        if (snippet_expand(sn->form_snip.command, sn->vars, nullptr, 0, text, sizeof text) != TE_OK) {
            toast(sn, "Snippet too long to send");
            return;
        }
        send_or_confirm(sn, text);
        relayout_form(sn);
        return;
    }
    char title[128] = { 0 };
    (void)str_fmt(title, sizeof title, "Send: %s", sn->form_snip.name);
    form_init(sn->form, F_VARS, title, scope == TE_SNIP_TO_PANE ? "Send" : "Next");
    char first[200] = { 0 };
    snippet_first_line(sn->form_snip.command, first, sizeof first);
    (void)str_copy(sn->form->message, sizeof sn->form->message, first);
    for (size_t i = 0; i < sn->nvars; i++) {
        te_form_field *fl = form_add(sn->form, FD_VAR + (int)i, TE_FIELD_TEXT, sn->vars[i], memo_get(sn, sn->vars[i]));
        if (fl != nullptr) {
            fl->maxlen = TE_SNIP_VALUE_MAX;
        }
    }
    form_focus_first(sn->form);
    relayout_form(sn);
}

/* ------------------------------------------------------------------------- */
/* Dialogs */

static void open_name_form(te_snippets *sn, int purpose, const char *title, const char *ok, const char *value)
{
    form_init(sn->form, purpose, title, ok);
    te_form_field *fl = form_add(sn->form, FD_NAME, TE_FIELD_TEXT, "Name", value);
    if (fl != nullptr) {
        fl->maxlen = TE_SESS_NAME_MAX;
    }
    form_focus_first(sn->form);
}

static void open_edit_form(te_snippets *sn, int purpose, const te_snippet *s, const char *title)
{
    form_init(sn->form, purpose, title, "Save");
    (void)str_copy(sn->form->message, sizeof sn->form->message,
                   "Write {name} where a value should be asked for before sending. Enter starts a new line; "
                   TE_MOD_LINK_NAME "+Enter saves.");
    te_form_field *fl = form_add(sn->form, FD_NAME, TE_FIELD_TEXT, "Name", s->name);
    if (fl != nullptr) fl->maxlen = TE_SESS_NAME_MAX;
    form_set_choices(form_add(sn->form, FD_FOLDER, TE_FIELD_CHOICE, "Folder", nullptr), sn->folder_choices,
                     sn->nfolders, folder_choice_of(sn, s->folder));
    fl = form_add(sn->form, FD_DESC, TE_FIELD_TEXT, "Description", s->description);
    if (fl != nullptr) {
        fl->maxlen = TE_SNIP_DESC_MAX;
        (void)str_copy(fl->placeholder, sizeof fl->placeholder, "optional");
    }
    fl = form_add(sn->form, FD_COMMAND, TE_FIELD_MULTILINE, "Command", s->command);
    if (fl != nullptr) {
        fl->maxlen = TE_SNIP_CMD_MAX;
        (void)str_copy(fl->placeholder, sizeof fl->placeholder, "show ip bgp {prefix}");
    }
    fl = form_add(sn->form, FD_ENTER, TE_FIELD_CHECK, "Press Enter", nullptr);
    if (fl != nullptr) fl->checked = s->enter;
    sn->form->focus = s->name[0] == '\0' ? 0 : 3;
}

static void save_error(te_snippets *sn, te_err rc, const char *what)
{
    char msg[200] = { 0 };
    if (rc == TE_ERR_EXISTS) {
        (void)str_fmt(msg, sizeof msg, "%s already exists in this folder", what);
    } else if (rc == TE_ERR_INVAL) {
        (void)str_copy(msg, sizeof msg, "Invalid name or folder");
    } else {
        (void)str_fmt(msg, sizeof msg, "Could not save: %s", te_strerror(rc));
    }
    form_set_error(sn->form, msg);
}

static size_t count_in(const te_snippets *sn, const char *path)
{
    size_t n = 0;
    size_t plen = strlen(path);
    for (size_t i = 0; i < sn->store.len; i++) {
        const te_store_node *nd = &sn->store.nodes[i];
        if (!nd->folder && strncmp(nd->path, path, plen) == 0 && (nd->path[plen] == '\0' || nd->path[plen] == '/')) {
            n++;
        }
    }
    return n;
}

static void new_snippet_in(te_snippets *sn, const char *folder)
{
    te_snippet s = { 0 };
    snippet_defaults(&s);
    (void)str_copy(s.folder, sizeof s.folder, folder);
    open_edit_form(sn, F_NEW, &s, "New snippet");
}

void snippets_menu(te_snippets *sn, int id)
{
    const te_store_node *n = node(sn, sn->menu_node);
    const char *here = n != nullptr ? n->path : "";
    switch (id) {
    case M_SEND:     snippets_send(sn, sn->menu_node, TE_SNIP_TO_PANE); break;
    case M_SEND_TAB: snippets_send(sn, sn->menu_node, TE_SNIP_TO_TAB); break;
    case M_SEND_ALL: snippets_send(sn, sn->menu_node, TE_SNIP_TO_ALL); break;
    case M_COPY:
        if (n != nullptr && n->snip != nullptr && sn->host.copy != nullptr) {
            sn->host.copy(sn->host.user, n->snip->command);
            toast(sn, "Command copied");
        }
        break;
    case M_EDIT:
        if (n != nullptr && n->snip != nullptr) {
            open_edit_form(sn, F_EDIT, n->snip, "Edit snippet");
            (void)str_copy(sn->form_folder, sizeof sn->form_folder, n->path);
            (void)str_copy(sn->form_name, sizeof sn->form_name, n->name);
        }
        break;
    case M_DUPLICATE:
        if (n != nullptr && n->snip != nullptr) {
            te_snippet copy = *n->snip;
            char nm[TE_SESS_NAME_MAX + 1] = { 0 };
            size_t keep = ui_text_fit(n->name, TE_SESS_NAME_MAX - 7);
            (void)str_copy_n(nm, sizeof nm, n->name, keep);
            (void)str_append(nm, sizeof nm, " (copy)");
            (void)str_copy(copy.name, sizeof copy.name, nm);
            open_edit_form(sn, F_NEW, &copy, "Duplicate snippet");
        }
        break;
    case M_RENAME:
        if (n != nullptr && n->snip != nullptr) {
            open_name_form(sn, F_RENAME, "Rename snippet", "Rename", n->name);
            sn->form_snip = *n->snip;
            (void)str_copy(sn->form_folder, sizeof sn->form_folder, n->path);
            (void)str_copy(sn->form_name, sizeof sn->form_name, n->name);
        }
        break;
    case M_DELETE:
        if (n != nullptr && !n->folder) {
            form_init(sn->form, F_DELETE, "Delete snippet", "Delete");
            (void)str_fmt(sn->form->message, sizeof sn->form->message,
                          "Delete the snippet \"%s\"? This cannot be undone.", n->name);
            sn->form->danger = true;
            sn->form->focus = 1;
            (void)str_copy(sn->form_folder, sizeof sn->form_folder, n->path);
            (void)str_copy(sn->form_name, sizeof sn->form_name, n->name);
        }
        break;
    case M_NEW:
        new_snippet_in(sn, here);
        break;
    case M_NEW_FOLDER:
        open_name_form(sn, F_FOLDER_NEW, "New folder", "Create", "");
        (void)str_copy(sn->form_folder, sizeof sn->form_folder, here);
        break;
    case M_RENAME_FOLDER:
        if (n != nullptr && n->folder) {
            open_name_form(sn, F_FOLDER_RENAME, "Rename folder", "Rename", n->name);
            (void)str_copy(sn->form_folder, sizeof sn->form_folder, n->path);
        }
        break;
    case M_DELETE_FOLDER:
        if (n != nullptr && n->folder) {
            size_t count = count_in(sn, n->path);
            form_init(sn->form, F_FOLDER_DELETE, "Delete folder", "Delete");
            if (count > 0) {
                (void)str_fmt(sn->form->message, sizeof sn->form->message,
                              "Delete the folder \"%s\" and the %zu snippet%s in it? This cannot be undone.", n->name,
                              count, count == 1 ? "" : "s");
            } else {
                (void)str_fmt(sn->form->message, sizeof sn->form->message, "Delete the empty folder \"%s\"?", n->name);
            }
            sn->form->danger = true;
            sn->form->focus = 1;
            (void)str_copy(sn->form_folder, sizeof sn->form_folder, n->path);
        }
        break;
    case M_EXPAND_ALL:
    case M_COLLAPSE_ALL:
        for (size_t i = 0; i < sn->store.len; i++) {
            sn->store.nodes[i].expanded = id == M_EXPAND_ALL;
        }
        snippets_rebuild(sn);
        break;
    case M_RELOAD:
        snippets_reload(sn);
        toast(sn, "Snippets reloaded");
        break;
    default:
        break;
    }
    relayout_form(sn);
}

static bool snippet_from_form(te_snippets *sn, te_snippet *s)
{
    const te_form *f = sn->form;
    snippet_defaults(s);
    char name[TE_SESS_NAME_MAX + 2] = { 0 };
    (void)str_copy(name, sizeof name, form_value(f, FD_NAME));
    char *nm = str_trim(name);
    if (str_copy(s->name, sizeof s->name, nm) != TE_OK || !snippet_name_valid(s->name)) {
        form_set_error(sn->form, NAME_RULES);
        return false;
    }
    size_t fc = form_choice(f, FD_FOLDER);
    (void)str_copy(s->folder, sizeof s->folder, fc < sn->nfolders ? sn->folder_paths[fc] : "");
    if (str_copy(s->description, sizeof s->description, form_value(f, FD_DESC)) != TE_OK ||
        str_copy(s->command, sizeof s->command, form_value(f, FD_COMMAND)) != TE_OK) {
        form_set_error(sn->form, "Too long");
        return false;
    }
    /* Trailing blank lines would only send empty Enters. */
    size_t len = strlen(s->command);
    while (len > 0 && (s->command[len - 1] == '\n' || s->command[len - 1] == ' ' || s->command[len - 1] == '\t')) {
        s->command[--len] = '\0';
    }
    s->enter = form_checked(f, FD_ENTER);
    const char *why = nullptr;
    if (!snippet_validate(s, &why)) {
        form_set_error(sn->form, why);
        return false;
    }
    return true;
}

void snippets_submit(te_snippets *sn)
{
    te_form *f = sn->form;
    te_err rc = TE_OK;
    char msg[200] = { 0 };
    switch (f->purpose) {
    case F_NEW:
    case F_EDIT: {
        te_snippet s = { 0 };
        if (!snippet_from_form(sn, &s)) {
            return;
        }
        bool edit = f->purpose == F_EDIT;
        rc = store_save_snippet(&sn->store, &s, edit ? sn->form_folder : nullptr, edit ? sn->form_name : nullptr);
        if (rc != TE_OK) {
            save_error(sn, rc, "A snippet with this name");
            return;
        }
        after_store_change(sn);
        int fi = store_find_folder(&sn->store, s.folder);
        if (fi >= 0) {
            sn->store.nodes[fi].expanded = true;
            snippets_rebuild(sn);
        }
        int si = store_find_session(&sn->store, s.folder, s.name);
        if (si >= 0) select_node(sn, si);
        (void)str_fmt(msg, sizeof msg, edit ? "Saved %s" : "Created %s", s.name);
        toast(sn, msg);
        break;
    }
    case F_RENAME: {
        te_snippet s = sn->form_snip;
        char name[TE_SESS_NAME_MAX + 2] = { 0 };
        (void)str_copy(name, sizeof name, form_value(f, FD_NAME));
        if (str_copy(s.name, sizeof s.name, str_trim(name)) != TE_OK || !snippet_name_valid(s.name)) {
            form_set_error(f, NAME_RULES);
            return;
        }
        if (strcmp(s.name, sn->form_name) != 0) {
            rc = store_save_snippet(&sn->store, &s, sn->form_folder, sn->form_name);
            if (rc != TE_OK) {
                save_error(sn, rc, "A snippet with this name");
                return;
            }
            after_store_change(sn);
            int si = store_find_session(&sn->store, s.folder, s.name);
            if (si >= 0) select_node(sn, si);
        }
        break;
    }
    case F_DELETE: {
        int pos = vis_pos(sn, store_find_session(&sn->store, sn->form_folder, sn->form_name));
        rc = store_delete_session(&sn->store, sn->form_folder, sn->form_name);
        if (rc != TE_OK) {
            (void)str_fmt(msg, sizeof msg, "Could not delete: %s", te_strerror(rc));
            form_set_error(f, msg);
            return;
        }
        after_store_change(sn);
        if (pos >= 0 && sn->nvis > 0) {
            select_node(sn, sn->vis[TE_MIN((size_t)pos, sn->nvis - 1)]);
        }
        (void)str_fmt(msg, sizeof msg, "Deleted %s", sn->form_name);
        toast(sn, msg);
        break;
    }
    case F_FOLDER_NEW:
    case F_FOLDER_RENAME: {
        const char *name = form_value(f, FD_NAME);
        if (!snippet_name_valid(name)) {
            form_set_error(f, NAME_RULES);
            return;
        }
        rc = f->purpose == F_FOLDER_NEW ? store_create_folder(&sn->store, sn->form_folder, name)
                                        : store_rename_folder(&sn->store, sn->form_folder, name);
        if (rc != TE_OK) {
            save_error(sn, rc, "A folder with this name");
            return;
        }
        if (f->purpose == F_FOLDER_NEW) {
            int pi = store_find_folder(&sn->store, sn->form_folder);
            if (pi >= 0) sn->store.nodes[pi].expanded = true;
        }
        after_store_change(sn);
        break;
    }
    case F_FOLDER_DELETE:
        rc = store_delete_folder(&sn->store, sn->form_folder);
        after_store_change(sn);
        if (rc != TE_OK) {
            form_set_error(f, rc == TE_ERR_EXISTS ? "The folder holds files FeTerm did not create; it was left alone."
                                                  : "Could not delete the folder.");
            return;
        }
        toast(sn, "Folder deleted");
        break;
    case F_VARS: {
        const char *values[TE_SNIP_VARS_MAX] = { 0 };
        for (size_t i = 0; i < sn->nvars; i++) {
            values[i] = form_value(f, FD_VAR + (int)i);
            memo_put(sn, sn->vars[i], values[i]);
        }
        char text[TE_SNIP_SEND_MAX] = { 0 };
        rc = snippet_expand(sn->form_snip.command, sn->vars, values, sn->nvars, text, sizeof text);
        if (rc != TE_OK) {
            form_set_error(f, "The command is too long with these values");
            return;
        }
        f->open = false;
        send_or_confirm(sn, text);   /* may open the confirmation in the same dialog */
        explicit_bzero(text, sizeof text);
        relayout_form(sn);
        return;
    }
    case F_CONFIRM_ALL:
        f->open = false;
        deliver(sn, sn->pending);
        explicit_bzero(sn->pending, sizeof sn->pending);
        return;
    default:
        break;
    }
    f->open = false;
}

/* ------------------------------------------------------------------------- */
/* Menus and input */

static void open_menu(te_snippets *sn, int idx, float x, float y)
{
    te_painter p = metrics(sn);
    te_menu_item items[TE_MENU_MAX_ITEMS] = { 0 };
    size_t n = 0;
    const te_store_node *nd = node(sn, idx);
    bool rw = sn->store_ok;
    if (nd != nullptr && !nd->folder) {
        items[n++] = menu_item(M_SEND, "Send", "Enter", true);
        items[n++] = menu_item(M_SEND_TAB, "Send to all panes in tab", "", true);
        items[n++] = menu_item(M_SEND_ALL, "Send to all tabs", "", true);
        items[n] = menu_item(M_COPY, "Copy command", "", true);
        items[n++].separator_before = true;
        items[n++] = menu_item(M_EDIT, "Edit...", "", rw);
        items[n++] = menu_item(M_DUPLICATE, "Duplicate...", "", rw);
        items[n++] = menu_item(M_RENAME, "Rename...", "F2", rw);
        items[n] = menu_item(M_DELETE, "Delete...", "Del", rw);
        items[n].danger = true;
        items[n++].separator_before = true;
    } else if (nd != nullptr) {
        items[n++] = menu_item(M_NEW, "New snippet here...", "", rw);
        items[n++] = menu_item(M_NEW_FOLDER, "New folder here...", "", rw);
        items[n] = menu_item(M_RENAME_FOLDER, "Rename...", "F2", rw);
        items[n++].separator_before = true;
        items[n] = menu_item(M_DELETE_FOLDER, "Delete folder...", "Del", rw);
        items[n].danger = true;
        items[n++].separator_before = true;
    } else {
        items[n++] = menu_item(M_NEW, "New snippet...", "", rw);
        items[n++] = menu_item(M_NEW_FOLDER, "New folder...", "", rw);
        items[n] = menu_item(M_EXPAND_ALL, "Expand all", "", sn->store.len > 0);
        items[n++].separator_before = true;
        items[n++] = menu_item(M_COLLAPSE_ALL, "Collapse all", "", sn->store.len > 0);
        items[n++] = menu_item(M_RELOAD, "Reload", "", rw);
    }
    sn->menu_node = idx;
    menu_open(sn->menu, items, n, x, y, sn->win_w, sn->win_h, &p);
}

/* Toolbar buttons at the bottom: 0 new snippet, 1 new folder, -1 none. */
static int toolbar_hit(const te_snippets *sn, float x)
{
    float half = sn->w / 2.0f;
    float lx = x - sn->x;
    if (lx < 0.0f || lx >= sn->w || half <= 0.0f) return -1;
    return (int)(lx / half);
}

static const char *sel_folder(const te_snippets *sn)
{
    const te_store_node *sel = node(sn, sn->sel);
    return sel == nullptr ? "" : sel->path;
}

bool snippets_button(te_snippets *sn, float x, float y, int button, bool down, uint8_t clicks, uint32_t mods)
{
    (void)mods;
    sn->mouse_x = x;
    sn->mouse_y = y;
    if (!down || !inside(sn, x, y)) {
        return inside(sn, x, y);
    }
    if (y < tree_top(sn)) {
        return true;   /* the filter box: typing goes there */
    }
    if (y >= tree_bottom(sn)) {
        if (button == 0 && y >= tree_bottom(sn) + info_h(sn) && sn->store_ok) {
            int t = toolbar_hit(sn, x);
            if (t == 0) {
                new_snippet_in(sn, sel_folder(sn));
            } else if (t == 1) {
                open_name_form(sn, F_FOLDER_NEW, "New folder", "Create", "");
                (void)str_copy(sn->form_folder, sizeof sn->form_folder, sel_folder(sn));
            }
            relayout_form(sn);
        }
        return true;
    }
    int idx = node_at(sn, y);
    if (button == 2) {
        if (idx >= 0) select_node(sn, idx);
        open_menu(sn, idx, x, y);   /* right-click only ever opens a menu */
        return true;
    }
    if (button != 0 || idx < 0) {
        return true;
    }
    select_node(sn, idx);
    const te_store_node *n = node(sn, idx);
    if (n != nullptr && n->folder) {
        toggle_folder(sn, idx);
    } else if (clicks >= 2) {
        snippets_send(sn, idx, TE_SNIP_TO_PANE);
    }
    return true;
}

void snippets_motion(te_snippets *sn, float x, float y)
{
    sn->mouse_x = x;
    sn->mouse_y = y;
    sn->hover = inside(sn, x, y) ? node_at(sn, y) : -1;
}

bool snippets_wheel(te_snippets *sn, float dy)
{
    size_t fit = rows_fit(sn);
    size_t max = sn->nvis > fit ? sn->nvis - fit : 0;
    int lines = (int)(dy * 3.0f);
    if (lines > 0) {
        sn->scroll = (size_t)lines > sn->scroll ? 0 : sn->scroll - (size_t)lines;
    } else if (lines < 0) {
        sn->scroll += (size_t)(-lines);
        if (sn->scroll > max) sn->scroll = max;
    }
    return true;
}

static void move_sel(te_snippets *sn, int dir)
{
    if (sn->nvis == 0) {
        return;
    }
    int pos = vis_pos(sn, sn->sel);
    int np = pos < 0 ? 0 : pos + dir;
    np = TE_CLAMP(np, 0, (int)sn->nvis - 1);
    select_node(sn, sn->vis[np]);
}

bool snippets_key(te_snippets *sn, te_key key, uint32_t mods)
{
    /* Only a row that is shown can be sent, renamed or deleted (not one the filter hides). */
    const te_store_node *n = vis_pos(sn, sn->sel) >= 0 ? node(sn, sn->sel) : nullptr;
    switch (key) {
    case TE_KEY_ESCAPE:
        if (sn->filter[0] != '\0') {
            sn->filter[0] = '\0';
            snippets_rebuild(sn);
            return true;
        }
        return false;
    case TE_KEY_UP:        move_sel(sn, -1); break;
    case TE_KEY_DOWN:      move_sel(sn, 1); break;
    case TE_KEY_PAGE_UP:   move_sel(sn, -(int)TE_MAX(rows_fit(sn), (size_t)1)); break;
    case TE_KEY_PAGE_DOWN: move_sel(sn, (int)TE_MAX(rows_fit(sn), (size_t)1)); break;
    case TE_KEY_HOME:      if (sn->nvis > 0) select_node(sn, sn->vis[0]); break;
    case TE_KEY_END:       if (sn->nvis > 0) select_node(sn, sn->vis[sn->nvis - 1]); break;
    case TE_KEY_LEFT:
        if (n != nullptr && n->folder && n->expanded) {
            toggle_folder(sn, sn->sel);
        } else if (n != nullptr && n->parent >= 0) {
            select_node(sn, n->parent);
        }
        break;
    case TE_KEY_RIGHT:
        if (n != nullptr && n->folder && !n->expanded) {
            toggle_folder(sn, sn->sel);
        }
        break;
    case TE_KEY_ENTER:
        if (n != nullptr && n->folder) {
            toggle_folder(sn, sn->sel);
        } else if (n != nullptr) {
            snippets_send(sn, sn->sel, TE_SNIP_TO_PANE);
        }
        break;
    case TE_KEY_DELETE:
        if (n != nullptr) {
            sn->menu_node = sn->sel;
            snippets_menu(sn, n->folder ? M_DELETE_FOLDER : M_DELETE);
        }
        break;
    case TE_KEY_F2:
        if (n != nullptr) {
            sn->menu_node = sn->sel;
            snippets_menu(sn, n->folder ? M_RENAME_FOLDER : M_RENAME);
        }
        break;
    case TE_KEY_F10:
        if ((mods & TE_MOD_SHIFT) != 0) {
            int pos = vis_pos(sn, sn->sel);
            float my = pos >= 0 ? tree_top(sn) + (float)((size_t)pos - TE_MIN((size_t)pos, sn->scroll) + 1) * row_h(sn)
                                : tree_top(sn);
            open_menu(sn, sn->sel, sn->x + sn->cell_w * 4.0f, my);
        }
        break;
    case TE_KEY_BACKSPACE: {
        size_t len = strlen(sn->filter);
        if (len > 0) {
            len--;
            while (len > 0 && ((unsigned char)sn->filter[len] & 0xC0u) == 0x80u) len--;
            sn->filter[len] = '\0';
            snippets_rebuild(sn);
        }
        break;
    }
    default:
        break;
    }
    relayout_form(sn);
    return true;
}

void snippets_text(te_snippets *sn, const char *utf8)
{
    size_t len = strlen(sn->filter);
    size_t add = strnlen(utf8, 64);
    for (size_t i = 0; i < add; i++) {
        if ((unsigned char)utf8[i] < 0x20 || utf8[i] == 0x7F) {
            return;
        }
    }
    if (len + add >= sizeof sn->filter) {
        return;
    }
    memcpy(sn->filter + len, utf8, add);
    sn->filter[len + add] = '\0';
    snippets_rebuild(sn);
    if (sn->nvis > 0 && (sn->sel < 0 || vis_pos(sn, sn->sel) < 0)) {
        for (size_t i = 0; i < sn->nvis; i++) {
            const te_store_node *n = node(sn, sn->vis[i]);
            if (n != nullptr && !n->folder) {
                select_node(sn, sn->vis[i]);
                break;
            }
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Drawing */

void snippets_draw(const te_snippets *sn, const te_painter *p, const te_ui_colors *c, bool focused)
{
    float s = p->scale;
    float cols_f = sn->w / p->cell_w;
    size_t cols = cols_f > 4.0f ? (size_t)cols_f : 4;
    /* Filter box */
    float fy = sn->y + p->cell_h * 0.3f;
    float fh = filter_h(sn) - p->cell_h * 0.6f;
    float fx = sn->x + p->cell_w;
    float fw = sn->w - 2.0f * p->cell_w;
    ui_rect(p, TE_LAYER_BASE, fx, fy, fw, fh, c->bg_alt, 1.0f);
    if (focused) {
        ui_frame(p, TE_LAYER_BASE, fx, fy, fw, fh, c->accent);
    }
    float ty = fy + (fh - p->cell_h) / 2.0f;
    ui_text(p, TE_LAYER_BASE, fx + p->cell_w * 0.5f, ty, "\xe2\x8c\x95", 1, c->muted, false);   /* ⌕ */
    size_t fcols = cols > 5 ? cols - 5 : 1;
    if (sn->filter[0] != '\0') {
        ui_text(p, TE_LAYER_BASE, fx + p->cell_w * 2.0f, ty, sn->filter, fcols, c->fg, false);
    } else {
        ui_text(p, TE_LAYER_BASE, fx + p->cell_w * 2.0f, ty, focused ? "Type to filter" : "Filter snippets", fcols,
                c->muted, false);
    }

    /* Tree */
    float top = tree_top(sn);
    float rh = row_h(sn);
    size_t fit = rows_fit(sn);
    if (sn->nvis == 0) {
        const char *msg = !sn->store_ok ? "Snippets folder unavailable"
                          : sn->filter[0] != '\0' ? "No matching snippets"
                                                  : "No saved snippets yet";
        ui_text(p, TE_LAYER_BASE, sn->x + p->cell_w * 1.5f, top + rh * 0.5f, msg, cols - 2, c->muted, false);
        if (sn->filter[0] == '\0' && sn->store_ok) {
            ui_text(p, TE_LAYER_BASE, sn->x + p->cell_w * 1.5f, top + rh * 1.7f, "Right-click to add one", cols - 2,
                    c->muted, false);
        }
    }
    for (size_t row = 0; row < fit && row + sn->scroll < sn->nvis; row++) {
        int idx = sn->vis[row + sn->scroll];
        const te_store_node *n = node(sn, idx);
        if (n == nullptr) {
            continue;
        }
        float ry = top + (float)row * rh;
        bool selected = idx == sn->sel;
        if (selected) {
            ui_rect(p, TE_LAYER_BASE, sn->x, ry, sn->w, rh, focused ? c->sel_bg : c->hover, 1.0f);
        } else if (idx == sn->hover) {
            ui_rect(p, TE_LAYER_BASE, sn->x, ry, sn->w, rh, c->hover, 0.6f);
        }
        uint32_t fg = selected && focused ? c->sel_fg : c->fg;
        uint32_t dim = selected && focused ? c->sel_fg : c->muted;
        float tyy = ry + (rh - p->cell_h) / 2.0f;
        size_t indent = 1 + (size_t)n->depth * 2;
        float x = sn->x + (float)indent * p->cell_w;
        size_t room = cols > indent + 1 ? cols - indent - 1 : 1;
        if (n->folder) {
            ui_text(p, TE_LAYER_BASE, x, tyy, n->expanded ? "\xe2\x96\xbe" : "\xe2\x96\xb8", 1, c->muted, false);  /* ▾ ▸ */
            ui_text(p, TE_LAYER_BASE, x + p->cell_w * 2.0f, tyy, n->name, room > 2 ? room - 2 : 1, fg, true);
            continue;
        }
        ui_text(p, TE_LAYER_BASE, x, tyy, "\xe2\x80\xba", 1, c->accent, true);   /* › */
        size_t name_room = room > 3 ? room - 3 : 1;
        ui_text(p, TE_LAYER_BASE, x + p->cell_w * 2.0f, tyy, n->name, name_room, fg, false);
        /* The first line of the command after the name, if there is room. */
        size_t used = ui_text_cols(n->name) + 2;
        if (n->snip != nullptr && name_room > used + 4) {
            char first[160] = { 0 };
            snippet_first_line(n->snip->command, first, sizeof first);
            ui_text(p, TE_LAYER_BASE, x + p->cell_w * (float)(2 + used), tyy, first, name_room - used, dim, false);
        }
    }
    if (sn->nvis > fit && fit > 0) {
        float track = tree_bottom(sn) - top;
        float th = track * (float)fit / (float)sn->nvis;
        if (th < p->cell_h) th = p->cell_h;
        float tyt = top + (track - th) * (float)sn->scroll / (float)(sn->nvis - fit);
        ui_rect(p, TE_LAYER_BASE, sn->x + sn->w - 4.0f * s, tyt, 3.0f * s, th, c->muted, 0.5f);
    }

    /* Details of the selected snippet */
    float iy = tree_bottom(sn);
    ui_rect(p, TE_LAYER_BASE, sn->x, iy, sn->w, s, c->border, 1.0f);
    const te_store_node *sel = node(sn, sn->sel);
    if (sel != nullptr && sel->snip != nullptr) {
        char first[160] = { 0 };
        snippet_first_line(sel->snip->command, first, sizeof first);
        const char *desc = sel->snip->description[0] != '\0' ? sel->snip->description : sel->name;
        ui_text(p, TE_LAYER_BASE, sn->x + p->cell_w, iy + p->cell_h * 0.25f, desc, cols - 2, c->fg, false);
        ui_text(p, TE_LAYER_BASE, sn->x + p->cell_w, iy + p->cell_h * 1.35f, first, cols - 2, c->muted, false);
    } else {
        ui_text(p, TE_LAYER_BASE, sn->x + p->cell_w, iy + p->cell_h * 0.25f, "Double-click or Enter sends", cols - 2,
                c->muted, false);
        ui_text(p, TE_LAYER_BASE, sn->x + p->cell_w, iy + p->cell_h * 1.35f, "to the active terminal", cols - 2,
                c->muted, false);
    }

    /* Toolbar */
    float by = iy + info_h(sn);
    float bh = toolbar_h(sn);
    ui_rect(p, TE_LAYER_BASE, sn->x, by, sn->w, s, c->border, 1.0f);
    static const char *const buttons[] = { "+ Snippet", "+ Folder" };
    float half = sn->w / 2.0f;
    for (int i = 0; i < 2; i++) {
        size_t bc = ui_text_cols(buttons[i]);
        size_t broom = (size_t)(half / p->cell_w);
        float bx = sn->x + (float)i * half + (half - (float)TE_MIN(bc, broom) * p->cell_w) / 2.0f;
        bool hot = sn->mouse_y >= by && inside(sn, sn->mouse_x, sn->mouse_y) && toolbar_hit(sn, sn->mouse_x) == i;
        ui_text(p, TE_LAYER_BASE, bx, by + (bh - p->cell_h) / 2.0f, buttons[i], broom, hot ? c->accent : c->fg, false);
    }
}
