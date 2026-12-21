/*
 * Tabs and split panes. Each tab holds a binary tree: leaves are panes,
 * inner nodes split their area side by side ("vertical" divider) or one
 * above the other, at an adjustable ratio. Pure geometry: no drawing here.
 */
#ifndef TE_LAYOUT_H
#define TE_LAYOUT_H

#include <stdbool.h>
#include "common.h"

#define TE_MAX_TABS           32
#define TE_MAX_PANES_PER_TAB  16
#define TE_LAYOUT_MIN_RATIO   0.1f
#define TE_LAYOUT_MAX_RATIO   0.9f
#define TE_TAB_NAME_MAX       63   /* bytes of a user-given tab name, without the NUL */

struct te_pane;

typedef struct te_node te_node;
struct te_node {
    te_node        *parent;
    te_node        *a, *b;        /* children of a split; nullptr for a leaf */
    struct te_pane *pane;         /* leaf only */
    bool            side_by_side; /* split: a | b (else a above b) */
    float           ratio;        /* share of the split given to a */
    int             x, y, w, h;
    /* Root of a former tab inside a tab made by layout_tile_tabs: layout_untile_tab
     * turns it back into a tab with this name. */
    bool            cell;
    char            cell_name[TE_TAB_NAME_MAX + 1];
};

typedef struct te_tab {
    te_node        *root;
    struct te_pane *focus;
    bool            zoomed;       /* focus fills the whole tab */
    size_t          npanes;
    char            name[TE_TAB_NAME_MAX + 1];  /* set by the user; "": automatic title */
} te_tab;

typedef struct te_layout {
    te_tab tabs[TE_MAX_TABS];
    size_t ntabs;
    size_t active;
    int    divider;               /* divider thickness in pixels */
} te_layout;

void layout_init(te_layout *l, int divider_px);
/* Frees the tree nodes (not the panes). */
void layout_destroy(te_layout *l);

/* Append a tab holding pane p and make it active. */
[[nodiscard]] te_err layout_add_tab(te_layout *l, struct te_pane *p);
/* Split the active tab's focused pane; p goes right of / below it and gets focus. */
[[nodiscard]] te_err layout_split(te_layout *l, struct te_pane *p, bool side_by_side);
/* Remove a pane from wherever it is. Returns true when no tabs remain. */
bool layout_remove(te_layout *l, struct te_pane *p);

te_tab *layout_active(te_layout *l);
struct te_pane *layout_focus(const te_layout *l);
/* Focus p, switching to its tab. */
void layout_set_focus(te_layout *l, struct te_pane *p);
void layout_select_tab(te_layout *l, size_t idx);
void layout_cycle_tab(te_layout *l, int dir);
/*
 * Split all tabs: every tab becomes one cell of a grid in a single tab, in tab order,
 * row by row from the top left (a tab that was already split keeps its splits inside its
 * cell). rows comes from layout_grid_rows. The focused pane stays focused.
 * layout_tile_count says how many cells it would make: 0 when it cannot (one tab only,
 * or more than TE_MAX_PANES_PER_TAB panes in all).
 */
size_t layout_tile_count(const te_layout *l);
[[nodiscard]] te_err layout_tile_tabs(te_layout *l, size_t rows);
/* Rows for a grid of n cells over an area cols x rows character cells big: the count
 * that gives each cell the most room measured against an 80x24 terminal (fewer rows on
 * a tie). Rows hold n / rows cells each, the top ones one more when it does not divide. */
size_t layout_grid_rows(size_t n, int cols, int rows);
/* Revert to tabs: the cells of tab idx become tabs again where it stood, with their
 * names and splits back; in a tab split by hand, every pane gets a tab of its own.
 * layout_untile_count says how many tabs that makes (below 2: nothing to do). */
size_t layout_untile_count(const te_layout *l, size_t idx);
[[nodiscard]] te_err layout_untile_tab(te_layout *l, size_t idx);
/* Move tab from to position to (both < ntabs); the active tab stays active. */
void layout_move_tab(te_layout *l, size_t from, size_t to);
void layout_cycle_focus(te_layout *l, int dir);
void layout_toggle_zoom(te_layout *l);
/* Move the nearest divider of the matching orientation by step (fraction of the split). */
bool layout_resize(te_layout *l, int dx, int dy, float step);

/* Swap two panes of the same tab: the splits stay, the panes trade places (and sizes).
 * Unzooms that tab. False when they are not in one tab. */
bool layout_swap_panes(te_layout *l, struct te_pane *a, struct te_pane *b);
/* The pane after (dir > 0) or before p in its tab's order; nullptr when p is alone. */
struct te_pane *layout_swap_target(const te_layout *l, const struct te_pane *p, int dir);
/* The pane next to p on that side (dx or dy is -1/+1, the other 0); nullptr at the edge.
 * Uses the split geometry, so it works while zoomed; needs a layout_compute first. */
struct te_pane *layout_neighbor(const te_layout *l, const struct te_pane *p, int dx, int dy);

/* First column to show of a terminal `cols` wide in a pane showing `view` columns: the
 * current offset `off`, moved just enough to bring column `cursor` into view when
 * `follow`, and never past the end. 0 when everything fits. */
uint16_t layout_col_offset(uint16_t cols, uint16_t view, uint16_t off, uint16_t cursor, bool follow);

/* Compute rectangles for every pane in every tab within the given area. */
void layout_compute(te_layout *l, int x, int y, int w, int h);

/* The rectangle a pane would get from layout_split(l, p, side_by_side) once the layout
 * is computed again over the same area, so it can start at its final size. False
 * without a focused pane. */
[[nodiscard]] bool layout_split_rect(const te_layout *l, bool side_by_side, int r[4]);

/* Rectangle (x, y, w, h) computed for pane p. False if p is not in the layout. */
[[nodiscard]] bool layout_pane_rect(const te_layout *l, const struct te_pane *p, int r[4]);

size_t layout_tab_panes(const te_tab *t, struct te_pane **out, size_t max);
size_t layout_all_panes(const te_layout *l, struct te_pane **out, size_t max);
size_t layout_count_panes(const te_layout *l);
/* Panes visible in the active tab (only the focus when zoomed). */
size_t layout_visible_panes(const te_layout *l, struct te_pane **out, size_t max);
struct te_pane *layout_pane_at(const te_layout *l, int px, int py);
/* Index of the tab containing p, or -1. */
int layout_tab_of(const te_layout *l, const struct te_pane *p);

/* Divider under a point (within slop pixels), or nullptr. */
te_node *layout_divider_at(te_layout *l, int px, int py, int slop);
/* Move a divider so that it sits at the pointer. */
void layout_drag(te_node *split, int px, int py);
/* Divider rectangles of the active tab (x, y, w, h). */
size_t layout_dividers(const te_layout *l, int (*out)[4], size_t max);

#endif
