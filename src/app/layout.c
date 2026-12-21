#include "app/layout.h"

#include <stdlib.h>
#include <string.h>

#include "util/mem.h"

void layout_init(te_layout *l, int divider_px)
{
    memset(l, 0, sizeof *l);
    l->divider = divider_px > 0 ? divider_px : 1;
}

static void free_tree(te_node *n)
{
    if (n == nullptr) {
        return;
    }
    free_tree(n->a);
    free_tree(n->b);
    n->a = nullptr;
    n->b = nullptr;
    free(n);
}

void layout_destroy(te_layout *l)
{
    for (size_t i = 0; i < l->ntabs; i++) {
        free_tree(l->tabs[i].root);
        l->tabs[i].root = nullptr;
    }
    l->ntabs = 0;
    l->active = 0;
}

static te_node *new_leaf(struct te_pane *p)
{
    te_node *n = te_calloc(1, sizeof *n);
    if (n != nullptr) {
        n->pane = p;
        n->ratio = 0.5f;
    }
    return n;
}

te_err layout_add_tab(te_layout *l, struct te_pane *p)
{
    if (l == nullptr || p == nullptr) {
        return TE_ERR_INVAL;
    }
    if (l->ntabs >= TE_MAX_TABS) {
        return TE_ERR_RANGE;
    }
    te_node *n = new_leaf(p);
    if (n == nullptr) {
        return TE_ERR_NOMEM;
    }
    te_tab *t = &l->tabs[l->ntabs];
    memset(t, 0, sizeof *t);
    t->root = n;
    t->focus = p;
    t->npanes = 1;
    l->active = l->ntabs;
    l->ntabs++;
    return TE_OK;
}

te_tab *layout_active(te_layout *l)
{
    return l->ntabs > 0 && l->active < l->ntabs ? &l->tabs[l->active] : nullptr;
}

struct te_pane *layout_focus(const te_layout *l)
{
    return l->ntabs > 0 && l->active < l->ntabs ? l->tabs[l->active].focus : nullptr;
}

static te_node *find_leaf(te_node *n, const struct te_pane *p)
{
    if (n == nullptr) {
        return nullptr;
    }
    if (n->a == nullptr) {
        return n->pane == p ? n : nullptr;
    }
    te_node *r = find_leaf(n->a, p);
    return r != nullptr ? r : find_leaf(n->b, p);
}

te_err layout_split(te_layout *l, struct te_pane *p, bool side_by_side)
{
    te_tab *t = layout_active(l);
    if (t == nullptr || p == nullptr) {
        return TE_ERR_INVAL;
    }
    if (t->npanes >= TE_MAX_PANES_PER_TAB) {
        return TE_ERR_RANGE;
    }
    te_node *leaf = find_leaf(t->root, t->focus);
    if (leaf == nullptr) {
        return TE_ERR_NOTFOUND;
    }
    te_node *old = new_leaf(leaf->pane);
    te_node *fresh = new_leaf(p);
    if (old == nullptr || fresh == nullptr) {
        TE_FREE(old);
        TE_FREE(fresh);
        return TE_ERR_NOMEM;
    }
    /* The leaf becomes the split node so its parent link stays valid. */
    leaf->pane = nullptr;
    leaf->a = old;
    leaf->b = fresh;
    leaf->side_by_side = side_by_side;
    leaf->ratio = 0.5f;
    old->parent = leaf;
    fresh->parent = leaf;
    t->focus = p;
    t->zoomed = false;
    t->npanes++;
    return TE_OK;
}

static te_node *first_leaf(te_node *n)
{
    while (n != nullptr && n->a != nullptr) {
        n = n->a;
    }
    return n;
}

bool layout_remove(te_layout *l, struct te_pane *p)
{
    for (size_t ti = 0; ti < l->ntabs; ti++) {
        te_tab *t = &l->tabs[ti];
        te_node *leaf = find_leaf(t->root, p);
        if (leaf == nullptr) {
            continue;
        }
        te_node *parent = leaf->parent;
        if (parent == nullptr) {
            /* Last pane of this tab: drop the tab. */
            free_tree(t->root);
            memmove(&l->tabs[ti], &l->tabs[ti + 1], (l->ntabs - ti - 1) * sizeof l->tabs[0]);
            l->ntabs--;
            if (l->ntabs == 0) {
                l->active = 0;
                return true;
            }
            if (l->active > ti || l->active >= l->ntabs) {
                l->active = l->active > 0 ? l->active - 1 : 0;
            }
            return false;
        }
        /* Replace the parent split with the sibling subtree. */
        te_node *sib = parent->a == leaf ? parent->b : parent->a;
        te_node *grand = parent->parent;
        sib->parent = grand;
        if (parent->cell) {
            /* The cell lives on in what is left of it. */
            sib->cell = true;
            memcpy(sib->cell_name, parent->cell_name, sizeof sib->cell_name);
        }
        if (grand == nullptr) {
            t->root = sib;
        } else if (grand->a == parent) {
            grand->a = sib;
        } else {
            grand->b = sib;
        }
        free(leaf);
        free(parent);
        t->npanes--;
        if (t->focus == p) {
            te_node *f = first_leaf(sib);
            t->focus = f != nullptr ? f->pane : nullptr;
        }
        t->zoomed = false;
        return false;
    }
    return l->ntabs == 0;
}

int layout_tab_of(const te_layout *l, const struct te_pane *p)
{
    for (size_t i = 0; i < l->ntabs; i++) {
        if (find_leaf(l->tabs[i].root, p) != nullptr) {
            return (int)i;
        }
    }
    return -1;
}

void layout_set_focus(te_layout *l, struct te_pane *p)
{
    int ti = layout_tab_of(l, p);
    if (ti < 0) {
        return;
    }
    l->active = (size_t)ti;
    l->tabs[ti].focus = p;
}

/* ---- Split all tabs / revert to tabs ---- */

static size_t collect(te_node *n, struct te_pane **out, size_t max, size_t k);

static bool has_cell(const te_node *n)
{
    return n != nullptr && (n->cell || (n->a != nullptr && (has_cell(n->a) || has_cell(n->b))));
}

/* The cells under n, left to right: cell roots, and leaves outside any cell. */
static size_t gather_cells(te_node *n, te_node **out, size_t max, size_t k)
{
    if (n == nullptr) {
        return k;
    }
    if (n->cell || n->a == nullptr) {
        if (k < max) {
            out[k] = n;
        }
        return k + 1;
    }
    k = gather_cells(n->a, out, max, k);
    return gather_cells(n->b, out, max, k);
}

/* Free the splits above the cells (gather_cells' view), leaving the cells alone. */
static void free_above_cells(te_node *n)
{
    if (n == nullptr || n->cell || n->a == nullptr) {
        return;
    }
    free_above_cells(n->a);
    free_above_cells(n->b);
    free(n);
}

static size_t tab_cells(const te_tab *t)
{
    return has_cell(t->root) ? gather_cells(t->root, nullptr, 0, 0) : 1;
}

size_t layout_tile_count(const te_layout *l)
{
    if (l == nullptr || l->ntabs < 2) {
        return 0;
    }
    size_t cells = 0;
    size_t panes = 0;
    for (size_t i = 0; i < l->ntabs; i++) {
        cells += tab_cells(&l->tabs[i]);
        panes += l->tabs[i].npanes;
    }
    return panes <= TE_MAX_PANES_PER_TAB && cells >= 2 ? cells : 0;
}

size_t layout_grid_rows(size_t n, int cols, int rows)
{
    if (n < 2 || cols <= 0 || rows <= 0) {
        return 1;
    }
    size_t best = 1;
    double best_score = -1.0;
    for (size_t r = 1; r <= n; r++) {
        size_t per_row = (n + r - 1) / r;   /* the widest row */
        double w = (double)cols / (double)per_row / 80.0;
        double h = (double)rows / (double)r / 24.0;
        double score = w < h ? w : h;
        if (score > best_score + 1e-9) {
            best_score = score;
            best = r;
        }
    }
    return best;
}

/* k items in one line (side by side, or stacked), equal shares; pool holds k - 1 nodes. */
static te_node *chain(te_node **items, size_t k, bool side_by_side, te_node **pool, size_t *used)
{
    if (k == 1) {
        return items[0];
    }
    te_node *n = pool[(*used)++];
    n->side_by_side = side_by_side;
    n->ratio = 1.0f / (float)k;
    n->a = items[0];
    n->b = chain(items + 1, k - 1, side_by_side, pool, used);
    n->a->parent = n;
    n->b->parent = n;
    return n;
}

te_err layout_tile_tabs(te_layout *l, size_t rows)
{
    size_t n = layout_tile_count(l);
    if (n == 0) {
        return TE_ERR_INVAL;
    }
    /* Splits: n - 1 at most (n - rows inside the rows, rows - 1 between them). */
    te_node *pool[TE_MAX_PANES_PER_TAB] = { 0 };
    for (size_t i = 0; i + 1 < n; i++) {
        pool[i] = te_calloc(1, sizeof *pool[i]);
        if (pool[i] == nullptr) {
            for (size_t j = 0; j < i; j++) {
                free(pool[j]);
            }
            return TE_ERR_NOMEM;
        }
    }
    struct te_pane *focus = layout_focus(l);
    size_t panes = 0;
    te_node *cells[TE_MAX_PANES_PER_TAB] = { 0 };
    size_t k = 0;
    for (size_t i = 0; i < l->ntabs; i++) {
        te_tab *t = &l->tabs[i];
        panes += t->npanes;
        if (!has_cell(t->root)) {
            t->root->cell = true;   /* a plain tab: the whole of it is one cell */
            memcpy(t->root->cell_name, t->name, sizeof t->root->cell_name);
        }
        k = gather_cells(t->root, cells, TE_ARRAY_LEN(cells), k);
        free_above_cells(t->root);
    }
    for (size_t i = 0; i < k; i++) {
        cells[i]->parent = nullptr;
    }
    rows = TE_CLAMP(rows, (size_t)1, k);
    te_node *row_nodes[TE_MAX_PANES_PER_TAB] = { 0 };
    size_t used = 0;
    size_t at = 0;
    for (size_t r = 0; r < rows; r++) {
        size_t cnt = k / rows + (r < k % rows ? 1 : 0);
        row_nodes[r] = chain(cells + at, cnt, true, pool, &used);
        at += cnt;
    }
    te_node *root = chain(row_nodes, rows, false, pool, &used);
    for (size_t i = used; i + 1 < n; i++) {
        free(pool[i]);   /* not needed after all */
    }
    root->parent = nullptr;
    memset(l->tabs, 0, sizeof l->tabs);
    l->tabs[0].root = root;
    l->tabs[0].focus = focus != nullptr ? focus : first_leaf(root)->pane;
    l->tabs[0].npanes = panes;
    l->ntabs = 1;
    l->active = 0;
    return TE_OK;
}

size_t layout_untile_count(const te_layout *l, size_t idx)
{
    if (l == nullptr || idx >= l->ntabs) {
        return 0;
    }
    return gather_cells(l->tabs[idx].root, nullptr, 0, 0);
}

te_err layout_untile_tab(te_layout *l, size_t idx)
{
    size_t n = layout_untile_count(l, idx);
    if (n < 2) {
        return TE_ERR_INVAL;
    }
    if (l->ntabs - 1 + n > TE_MAX_TABS) {
        return TE_ERR_RANGE;
    }
    te_tab old = l->tabs[idx];
    te_node *cells[TE_MAX_PANES_PER_TAB] = { 0 };
    (void)gather_cells(old.root, cells, TE_ARRAY_LEN(cells), 0);
    free_above_cells(old.root);
    memmove(&l->tabs[idx + n], &l->tabs[idx + 1], (l->ntabs - idx - 1) * sizeof l->tabs[0]);
    size_t focus_at = 0;
    for (size_t i = 0; i < n; i++) {
        te_node *c = cells[i];
        te_tab *t = &l->tabs[idx + i];
        memset(t, 0, sizeof *t);
        memcpy(t->name, c->cell_name, sizeof t->name);
        c->parent = nullptr;
        c->cell = false;
        memset(c->cell_name, 0, sizeof c->cell_name);
        t->root = c;
        t->npanes = collect(c, nullptr, 0, 0);
        if (old.focus != nullptr && find_leaf(c, old.focus) != nullptr) {
            t->focus = old.focus;
            focus_at = i;
        } else {
            t->focus = first_leaf(c)->pane;
        }
    }
    l->ntabs += n - 1;
    if (l->active == idx) {
        l->active = idx + focus_at;
    } else if (l->active > idx) {
        l->active += n - 1;
    }
    return TE_OK;
}

void layout_move_tab(te_layout *l, size_t from, size_t to)
{
    if (l == nullptr || from >= l->ntabs || to >= l->ntabs || from == to) {
        return;
    }
    te_tab moving = l->tabs[from];
    if (from < to) {
        memmove(&l->tabs[from], &l->tabs[from + 1], (to - from) * sizeof l->tabs[0]);
    } else {
        memmove(&l->tabs[to + 1], &l->tabs[to], (from - to) * sizeof l->tabs[0]);
    }
    l->tabs[to] = moving;
    /* Keep the same tab active wherever it went. */
    if (l->active == from) {
        l->active = to;
    } else if (from < to && l->active > from && l->active <= to) {
        l->active--;
    } else if (from > to && l->active >= to && l->active < from) {
        l->active++;
    }
}

void layout_select_tab(te_layout *l, size_t idx)
{
    if (idx < l->ntabs) {
        l->active = idx;
    }
}

void layout_cycle_tab(te_layout *l, int dir)
{
    if (l->ntabs == 0) {
        return;
    }
    if (dir > 0) {
        l->active = (l->active + 1) % l->ntabs;
    } else {
        l->active = (l->active + l->ntabs - 1) % l->ntabs;
    }
}

static size_t collect(te_node *n, struct te_pane **out, size_t max, size_t k)
{
    if (n == nullptr) {
        return k;
    }
    if (n->a == nullptr) {
        if (k < max) {
            out[k] = n->pane;
        }
        return k + 1;
    }
    k = collect(n->a, out, max, k);
    return collect(n->b, out, max, k);
}

size_t layout_tab_panes(const te_tab *t, struct te_pane **out, size_t max)
{
    size_t n = collect(t->root, out, max, 0);
    return n < max ? n : max;
}

size_t layout_all_panes(const te_layout *l, struct te_pane **out, size_t max)
{
    size_t k = 0;
    for (size_t i = 0; i < l->ntabs; i++) {
        k = collect(l->tabs[i].root, out, max, k);
    }
    return k < max ? k : max;
}

size_t layout_count_panes(const te_layout *l)
{
    size_t n = 0;
    for (size_t i = 0; i < l->ntabs; i++) {
        n += l->tabs[i].npanes;
    }
    return n;
}

void layout_cycle_focus(te_layout *l, int dir)
{
    te_tab *t = layout_active(l);
    if (t == nullptr) {
        return;
    }
    struct te_pane *list[TE_MAX_PANES_PER_TAB] = { 0 };
    size_t n = layout_tab_panes(t, list, TE_ARRAY_LEN(list));
    for (size_t i = 0; i < n; i++) {
        if (list[i] == t->focus) {
            size_t j = dir > 0 ? (i + 1) % n : (i + n - 1) % n;
            t->focus = list[j];
            t->zoomed = false;
            return;
        }
    }
}

void layout_toggle_zoom(te_layout *l)
{
    te_tab *t = layout_active(l);
    if (t != nullptr && t->npanes > 1) {
        t->zoomed = !t->zoomed;
    }
}

bool layout_resize(te_layout *l, int dx, int dy, float step)
{
    te_tab *t = layout_active(l);
    if (t == nullptr) {
        return false;
    }
    te_node *n = find_leaf(t->root, t->focus);
    bool want_side = dx != 0;
    for (te_node *p = n != nullptr ? n->parent : nullptr; p != nullptr; p = p->parent) {
        if (p->side_by_side == want_side) {
            float d = (float)(want_side ? dx : dy) * step;
            p->ratio = TE_CLAMP(p->ratio + d, TE_LAYOUT_MIN_RATIO, TE_LAYOUT_MAX_RATIO);
            return true;
        }
    }
    return false;
}

static void compute_node(te_node *n, int x, int y, int w, int h, int div)
{
    if (n == nullptr) {
        return;
    }
    n->x = x;
    n->y = y;
    n->w = w > 0 ? w : 0;
    n->h = h > 0 ? h : 0;
    if (n->a == nullptr) {
        return;
    }
    if (n->side_by_side) {
        int aw = (int)((float)(w - div) * n->ratio);
        compute_node(n->a, x, y, aw, h, div);
        compute_node(n->b, x + aw + div, y, w - aw - div, h, div);
    } else {
        int ah = (int)((float)(h - div) * n->ratio);
        compute_node(n->a, x, y, w, ah, div);
        compute_node(n->b, x, y + ah + div, w, h - ah - div, div);
    }
}

/* A node's rectangle as compute_node gives it, ignoring zoom (which only moves leaves). */
static void node_rect(const te_node *n, int div, int r[4])
{
    if (n->parent == nullptr) {
        r[0] = n->x;
        r[1] = n->y;
        r[2] = n->w;
        r[3] = n->h;
        return;
    }
    const te_node *pn = n->parent;
    node_rect(pn, div, r);
    if (pn->side_by_side) {
        int aw = (int)((float)(r[2] - div) * pn->ratio);
        if (n == pn->a) {
            r[2] = aw;
        } else {
            r[0] += aw + div;
            r[2] = r[2] - aw - div;
        }
    } else {
        int ah = (int)((float)(r[3] - div) * pn->ratio);
        if (n == pn->a) {
            r[3] = ah;
        } else {
            r[1] += ah + div;
            r[3] = r[3] - ah - div;
        }
    }
    r[2] = r[2] > 0 ? r[2] : 0;
    r[3] = r[3] > 0 ? r[3] : 0;
}

bool layout_split_rect(const te_layout *l, bool side_by_side, int r[4])
{
    if (l->ntabs == 0) {
        return false;
    }
    const te_tab *t = &l->tabs[l->active];
    const te_node *leaf = find_leaf(t->root, t->focus);
    if (leaf == nullptr) {
        return false;
    }
    int f[4] = { 0 };
    node_rect(leaf, l->divider, f);
    /* The same arithmetic as compute_node for a fresh 0.5 split; the new pane is b. */
    if (side_by_side) {
        int aw = (int)((float)(f[2] - l->divider) * 0.5f);
        r[0] = f[0] + aw + l->divider;
        r[1] = f[1];
        r[2] = f[2] - aw - l->divider;
        r[3] = f[3];
    } else {
        int ah = (int)((float)(f[3] - l->divider) * 0.5f);
        r[0] = f[0];
        r[1] = f[1] + ah + l->divider;
        r[2] = f[2];
        r[3] = f[3] - ah - l->divider;
    }
    r[2] = r[2] > 0 ? r[2] : 0;
    r[3] = r[3] > 0 ? r[3] : 0;
    return true;
}

bool layout_swap_panes(te_layout *l, struct te_pane *a, struct te_pane *b)
{
    if (l == nullptr || a == nullptr || b == nullptr || a == b) {
        return false;
    }
    int ti = layout_tab_of(l, a);
    if (ti < 0 || ti != layout_tab_of(l, b)) {
        return false;   /* panes only trade places within one tab */
    }
    te_tab *t = &l->tabs[ti];
    te_node *na = find_leaf(t->root, a);
    te_node *nb = find_leaf(t->root, b);
    if (na == nullptr || nb == nullptr) {
        return false;
    }
    /* Only the panes move: the splits and their ratios stay where they are. */
    na->pane = b;
    nb->pane = a;
    t->zoomed = false;
    return true;
}

struct te_pane *layout_swap_target(const te_layout *l, const struct te_pane *p, int dir)
{
    int ti = layout_tab_of(l, p);
    if (ti < 0 || dir == 0) {
        return nullptr;
    }
    struct te_pane *list[TE_MAX_PANES_PER_TAB] = { 0 };
    size_t n = layout_tab_panes(&l->tabs[ti], list, TE_ARRAY_LEN(list));
    for (size_t i = 0; i < n && n > 1; i++) {
        if (list[i] == p) {
            return list[dir > 0 ? (i + 1) % n : (i + n - 1) % n];
        }
    }
    return nullptr;
}

static int overlap(int a0, int a1, int b0, int b1)
{
    int lo = a0 > b0 ? a0 : b0;
    int hi = a1 < b1 ? a1 : b1;
    return hi - lo;
}

/* Leaves of n with their (unzoomed) rectangles. */
static size_t collect_leaves(const te_node *n, int div, const te_node **out, int (*rects)[4], size_t max, size_t k)
{
    if (n == nullptr || k >= max) {
        return k;
    }
    if (n->a == nullptr) {
        out[k] = n;
        node_rect(n, div, rects[k]);
        return k + 1;
    }
    k = collect_leaves(n->a, div, out, rects, max, k);
    return collect_leaves(n->b, div, out, rects, max, k);
}

struct te_pane *layout_neighbor(const te_layout *l, const struct te_pane *p, int dx, int dy)
{
    int ti = layout_tab_of(l, p);
    if (ti < 0 || (dx == 0) == (dy == 0)) {
        return nullptr;
    }
    const te_node *leaves[TE_MAX_PANES_PER_TAB] = { 0 };
    int rects[TE_MAX_PANES_PER_TAB][4] = { { 0 } };
    size_t n = collect_leaves(l->tabs[ti].root, l->divider, leaves, rects, TE_ARRAY_LEN(leaves), 0);
    const int *pr = nullptr;
    for (size_t i = 0; i < n; i++) {
        if (leaves[i]->pane == p) {
            pr = rects[i];
        }
    }
    if (pr == nullptr) {
        return nullptr;
    }
    /* The nearest pane past that edge that shares some of it; ties go to the larger
     * shared length, then to the one closest to the pane's middle. */
    struct te_pane *best = nullptr;
    int best_gap = 0;
    int best_ov = 0;
    int best_mid = 0;
    for (size_t i = 0; i < n; i++) {
        const int *q = rects[i];
        if (leaves[i]->pane == p) {
            continue;
        }
        int gap = 0;
        int ov = 0;
        int mid = 0;
        if (dx != 0) {
            gap = dx > 0 ? q[0] - (pr[0] + pr[2]) : pr[0] - (q[0] + q[2]);
            ov = overlap(pr[1], pr[1] + pr[3], q[1], q[1] + q[3]);
            mid = abs((q[1] + q[3] / 2) - (pr[1] + pr[3] / 2));
        } else {
            gap = dy > 0 ? q[1] - (pr[1] + pr[3]) : pr[1] - (q[1] + q[3]);
            ov = overlap(pr[0], pr[0] + pr[2], q[0], q[0] + q[2]);
            mid = abs((q[0] + q[2] / 2) - (pr[0] + pr[2] / 2));
        }
        if (gap < 0 || ov <= 0) {
            continue;
        }
        if (best == nullptr || gap < best_gap || (gap == best_gap && (ov > best_ov || (ov == best_ov && mid < best_mid)))) {
            best = leaves[i]->pane;
            best_gap = gap;
            best_ov = ov;
            best_mid = mid;
        }
    }
    return best;
}

uint16_t layout_col_offset(uint16_t cols, uint16_t view, uint16_t off, uint16_t cursor, bool follow)
{
    if (view == 0 || cols <= view) {
        return 0;
    }
    uint16_t max = (uint16_t)(cols - view);
    if (off > max) {
        off = max;
    }
    if (follow) {
        if (cursor < off) {
            off = cursor;
        } else if ((uint32_t)cursor >= (uint32_t)off + view) {
            off = (uint16_t)(cursor - view + 1u);
        }
    }
    return off > max ? max : off;
}

void layout_compute(te_layout *l, int x, int y, int w, int h)
{
    for (size_t i = 0; i < l->ntabs; i++) {
        te_tab *t = &l->tabs[i];
        compute_node(t->root, x, y, w, h, l->divider);
        if (t->zoomed) {
            /* The zoomed pane takes the whole tab; the others keep their split sizes. */
            te_node *leaf = find_leaf(t->root, t->focus);
            if (leaf != nullptr) {
                leaf->x = x;
                leaf->y = y;
                leaf->w = w > 0 ? w : 0;
                leaf->h = h > 0 ? h : 0;
            }
        }
    }
}

bool layout_pane_rect(const te_layout *l, const struct te_pane *p, int r[4])
{
    for (size_t i = 0; i < l->ntabs; i++) {
        const te_node *leaf = find_leaf(l->tabs[i].root, p);
        if (leaf != nullptr) {
            r[0] = leaf->x;
            r[1] = leaf->y;
            r[2] = leaf->w;
            r[3] = leaf->h;
            return true;
        }
    }
    return false;
}

size_t layout_visible_panes(const te_layout *l, struct te_pane **out, size_t max)
{
    if (l->ntabs == 0 || l->active >= l->ntabs || max == 0) {
        return 0;
    }
    const te_tab *t = &l->tabs[l->active];
    if (t->zoomed && t->focus != nullptr) {
        out[0] = t->focus;
        return 1;
    }
    return layout_tab_panes(t, out, max);
}

static te_node *leaf_at(te_node *n, int px, int py)
{
    if (n == nullptr || px < n->x || py < n->y || px >= n->x + n->w || py >= n->y + n->h) {
        return nullptr;
    }
    if (n->a == nullptr) {
        return n;
    }
    te_node *r = leaf_at(n->a, px, py);
    return r != nullptr ? r : leaf_at(n->b, px, py);
}

struct te_pane *layout_pane_at(const te_layout *l, int px, int py)
{
    if (l->ntabs == 0 || l->active >= l->ntabs) {
        return nullptr;
    }
    const te_tab *t = &l->tabs[l->active];
    if (t->zoomed) {
        return t->focus;
    }
    te_node *n = leaf_at(t->root, px, py);
    return n != nullptr ? n->pane : nullptr;
}

static void divider_rect(const te_node *n, int div, int r[4])
{
    if (n->side_by_side) {
        r[0] = n->a->x + n->a->w;
        r[1] = n->y;
        r[2] = div;
        r[3] = n->h;
    } else {
        r[0] = n->x;
        r[1] = n->a->y + n->a->h;
        r[2] = n->w;
        r[3] = div;
    }
}

static te_node *divider_find(te_node *n, int px, int py, int slop, int div)
{
    if (n == nullptr || n->a == nullptr) {
        return nullptr;
    }
    int r[4] = { 0 };
    divider_rect(n, div, r);
    if (px >= r[0] - slop && px < r[0] + r[2] + slop && py >= r[1] - slop && py < r[1] + r[3] + slop) {
        return n;
    }
    te_node *hit = divider_find(n->a, px, py, slop, div);
    return hit != nullptr ? hit : divider_find(n->b, px, py, slop, div);
}

te_node *layout_divider_at(te_layout *l, int px, int py, int slop)
{
    te_tab *t = layout_active(l);
    if (t == nullptr || t->zoomed) {
        return nullptr;
    }
    return divider_find(t->root, px, py, slop, l->divider);
}

void layout_drag(te_node *s, int px, int py)
{
    if (s == nullptr || s->a == nullptr) {
        return;
    }
    float r = s->side_by_side ? (s->w > 0 ? (float)(px - s->x) / (float)s->w : 0.5f)
                              : (s->h > 0 ? (float)(py - s->y) / (float)s->h : 0.5f);
    s->ratio = TE_CLAMP(r, TE_LAYOUT_MIN_RATIO, TE_LAYOUT_MAX_RATIO);
}

static size_t collect_dividers(const te_node *n, int div, int (*out)[4], size_t max, size_t k)
{
    if (n == nullptr || n->a == nullptr) {
        return k;
    }
    if (k < max) {
        divider_rect(n, div, out[k]);
    }
    k++;
    k = collect_dividers(n->a, div, out, max, k);
    return collect_dividers(n->b, div, out, max, k);
}

size_t layout_dividers(const te_layout *l, int (*out)[4], size_t max)
{
    if (l->ntabs == 0 || l->active >= l->ntabs || l->tabs[l->active].zoomed) {
        return 0;
    }
    size_t n = collect_dividers(l->tabs[l->active].root, l->divider, out, max, 0);
    return n < max ? n : max;
}
