#include "ui/form.h"

#include <string.h>

#include "util/str.h"
#include "util/utf8.h"

#define ROW_H(f, p) ((f)->row_h > 0.0f ? (f)->row_h : (p)->cell_h * 1.7f)
#define PAD(p)      ((p)->cell_w * 2.0f)

void form_init(te_form *f, int purpose, const char *title, const char *ok_label)
{
    form_wipe(f);   /* a previous dialog may have held a password */
    memset(f, 0, sizeof *f);
    f->purpose = purpose;
    (void)str_copy(f->title, sizeof f->title, title != nullptr ? title : "");
    (void)str_copy(f->ok_label, sizeof f->ok_label, ok_label != nullptr ? ok_label : "OK");
    f->open = true;
}

te_form_field *form_add(te_form *f, int id, te_field_kind kind, const char *label, const char *value)
{
    if (f->n >= TE_FORM_MAX_FIELDS) {
        return nullptr;
    }
    te_form_field *fl = &f->f[f->n++];
    memset(fl, 0, sizeof *fl);
    fl->id = id;
    fl->kind = kind;
    fl->maxlen = kind == TE_FIELD_MULTILINE ? TE_FORM_VALUE_MAX - 1 : TE_FORM_LINE_MAX;
    (void)str_copy(fl->label, sizeof fl->label, label != nullptr ? label : "");
    if (value != nullptr) {
        (void)str_copy(fl->value, sizeof fl->value, value);
        fl->cursor = strlen(fl->value);
    }
    return fl;
}

te_form_field *form_get(te_form *f, int id)
{
    for (size_t i = 0; i < f->n; i++) {
        if (f->f[i].id == id) {
            return &f->f[i];
        }
    }
    return nullptr;
}

const te_form_field *form_cget(const te_form *f, int id)
{
    for (size_t i = 0; i < f->n; i++) {
        if (f->f[i].id == id) {
            return &f->f[i];
        }
    }
    return nullptr;
}

void form_set_choices(te_form_field *fl, const char *const *choices, size_t n, size_t selected)
{
    if (fl == nullptr) {
        return;
    }
    fl->choices = choices;
    fl->nchoices = n;
    fl->choice = selected < n ? selected : 0;
}

void form_show(te_form *f, int id, bool visible)
{
    te_form_field *fl = form_get(f, id);
    if (fl != nullptr) {
        fl->hidden = !visible;
    }
    if (f->focus >= 0 && (size_t)f->focus < f->n && f->f[f->focus].hidden) {
        form_focus_first(f);
    }
}

void form_focus_first(te_form *f)
{
    for (size_t i = 0; i < f->n; i++) {
        if (!f->f[i].hidden) {
            f->focus = (int)i;
            return;
        }
    }
    f->focus = (int)f->n;   /* no fields: the OK button */
}

void form_wipe(te_form *f)
{
    /* Never trust the count beyond the array (a form that was never set up). */
    size_t n = f->n < TE_FORM_MAX_FIELDS ? f->n : TE_FORM_MAX_FIELDS;
    for (size_t i = 0; i < n; i++) {
        explicit_bzero(f->f[i].value, sizeof f->f[i].value);
        f->f[i].cursor = 0;
        f->f[i].anchor = 0;
        f->f[i].sel = false;
    }
    f->dragging = false;
}

void form_set_error(te_form *f, const char *msg)
{
    (void)str_copy(f->error, sizeof f->error, msg != nullptr ? msg : "");
}

const char *form_value(const te_form *f, int id)
{
    const te_form_field *fl = form_cget(f, id);
    return fl != nullptr ? fl->value : "";
}

size_t form_choice(const te_form *f, int id)
{
    const te_form_field *fl = form_cget(f, id);
    return fl != nullptr ? fl->choice : 0;
}

bool form_checked(const te_form *f, int id)
{
    const te_form_field *fl = form_cget(f, id);
    return fl != nullptr && fl->checked;
}

/* ------------------------------------------------------------------------- */
/* Text editing */

static bool is_cont(char c)
{
    return ((unsigned char)c & 0xC0u) == 0x80u;
}

bool field_sel_range(const te_form_field *fl, size_t *a, size_t *b)
{
    size_t len = strlen(fl->value);
    if (!fl->sel || fl->anchor == fl->cursor || fl->anchor > len || fl->cursor > len) {
        return false;
    }
    *a = fl->anchor < fl->cursor ? fl->anchor : fl->cursor;
    *b = fl->anchor < fl->cursor ? fl->cursor : fl->anchor;
    return true;
}

/* Remove the selected bytes; true if there were any. */
static bool delete_sel(te_form_field *fl)
{
    size_t a = 0;
    size_t b = 0;
    if (!field_sel_range(fl, &a, &b)) {
        fl->sel = false;
        return false;
    }
    size_t cur = strlen(fl->value);
    memmove(fl->value + a, fl->value + b, cur - b + 1);
    fl->cursor = a;
    fl->sel = false;
    return true;
}

bool field_insert(te_form_field *fl, const char *utf8)
{
    /* Keep only complete, printable characters; numbers take digits only. */
    char clean[TE_FORM_VALUE_MAX] = { 0 };
    size_t k = 0;
    te_utf8_dec d = { 0 };
    size_t start = 0;
    for (size_t i = 0; utf8[i] != '\0' && k + 4 < sizeof clean; i++) {
        uint32_t cp = 0;
        te_utf8_res r = utf8_feed(&d, (uint8_t)utf8[i], &cp);
        if (r == TE_UTF8_MORE) {
            continue;
        }
        bool ml_ctrl = fl->kind == TE_FIELD_MULTILINE && (cp == '\n' || cp == '\t');
        if (r == TE_UTF8_DONE && fl->kind == TE_FIELD_MULTILINE && cp == '\r') {
            /* CR LF and lone CR from a paste become one new line. */
            if (utf8[i + 1] != '\n' && k + 4 < sizeof clean) clean[k++] = '\n';
            start = i + 1;
            continue;
        }
        if (r == TE_UTF8_DONE && (ml_ctrl || (cp >= 0x20 && cp != 0x7F && !(cp >= 0x80 && cp <= 0x9F))) &&
            (fl->kind != TE_FIELD_NUMBER || (cp >= '0' && cp <= '9'))) {
            size_t len = i + 1 - start;
            memcpy(clean + k, utf8 + start, len);
            k += len;
        }
        start = i + 1;
    }
    clean[k] = '\0';
    size_t cur = strlen(fl->value);
    size_t sa = 0;
    size_t sb = 0;
    size_t gone = field_sel_range(fl, &sa, &sb) ? sb - sa : 0;   /* typing replaces the selection */
    if (k == 0 || cur - gone + k > fl->maxlen || cur - gone + k >= sizeof fl->value || fl->cursor > cur) {
        return false;
    }
    if (gone > 0) {
        (void)delete_sel(fl);
        cur -= gone;
    }
    fl->sel = false;
    memmove(fl->value + fl->cursor + k, fl->value + fl->cursor, cur - fl->cursor + 1);
    memcpy(fl->value + fl->cursor, clean, k);
    fl->cursor += k;
    return true;
}

void field_backspace(te_form_field *fl)
{
    if (delete_sel(fl)) {
        return;
    }
    size_t cur = strlen(fl->value);
    if (fl->cursor == 0 || fl->cursor > cur) {
        return;
    }
    size_t s = fl->cursor - 1;
    while (s > 0 && is_cont(fl->value[s])) {
        s--;
    }
    memmove(fl->value + s, fl->value + fl->cursor, cur - fl->cursor + 1);
    fl->cursor = s;
}

void field_delete(te_form_field *fl)
{
    if (delete_sel(fl)) {
        return;
    }
    size_t cur = strlen(fl->value);
    if (fl->cursor >= cur) {
        return;
    }
    size_t e = fl->cursor + 1;
    while (e < cur && is_cont(fl->value[e])) {
        e++;
    }
    memmove(fl->value + fl->cursor, fl->value + e, cur - e + 1);
}

void field_move(te_form_field *fl, int dir)
{
    size_t cur = strlen(fl->value);
    if (dir < 0 && fl->cursor > 0) {
        fl->cursor--;
        while (fl->cursor > 0 && is_cont(fl->value[fl->cursor])) {
            fl->cursor--;
        }
    } else if (dir > 0 && fl->cursor < cur) {
        fl->cursor++;
        while (fl->cursor < cur && is_cont(fl->value[fl->cursor])) {
            fl->cursor++;
        }
    }
}

/* Byte offset where the line holding pos starts. */
static size_t line_start(const char *v, size_t pos)
{
    while (pos > 0 && v[pos - 1] != '\n') pos--;
    return pos;
}

/* Byte offset at display column col of the line starting at ls (or its end). */
static size_t line_at_col(const char *v, size_t ls, size_t col)
{
    char line[TE_FORM_VALUE_MAX] = { 0 };
    size_t len = strcspn(v + ls, "\n");
    (void)str_copy_n(line, sizeof line, v + ls, len);
    return ls + ui_text_fit(line, col);
}

static size_t col_of(const char *v, size_t ls, size_t pos)
{
    char before[TE_FORM_VALUE_MAX] = { 0 };
    (void)str_copy_n(before, sizeof before, v + ls, pos - ls);
    return ui_text_cols(before);
}

bool field_move_line(te_form_field *fl, int dir)
{
    const char *v = fl->value;
    size_t cur = strlen(v);
    if (fl->cursor > cur) fl->cursor = cur;
    size_t ls = line_start(v, fl->cursor);
    size_t col = col_of(v, ls, fl->cursor);
    if (dir < 0) {
        if (ls == 0) return false;
        fl->cursor = line_at_col(v, line_start(v, ls - 1), col);
        return true;
    }
    size_t le = ls + strcspn(v + ls, "\n");
    if (v[le] == '\0') return false;
    fl->cursor = line_at_col(v, le + 1, col);
    return true;
}

/* ------------------------------------------------------------------------- */
/* Input */

static void move_focus(te_form *f, int dir)
{
    int total = (int)f->n + 2;
    int i = f->focus;
    for (int k = 0; k < total; k++) {
        i = ((i + dir) % total + total) % total;
        if (i >= (int)f->n || !f->f[i].hidden) {
            f->focus = i;
            return;
        }
    }
}

static te_form_result cycle_choice(te_form_field *fl, int dir)
{
    if (fl->kind == TE_FIELD_CHECK) {
        fl->checked = !fl->checked;
        return TE_FORM_CHANGED;
    }
    if (fl->kind != TE_FIELD_CHOICE || fl->nchoices == 0) {
        return TE_FORM_NONE;
    }
    size_t n = fl->nchoices;
    fl->choice = dir > 0 ? (fl->choice + 1) % n : (fl->choice + n - 1) % n;
    return TE_FORM_CHANGED;
}

static char ascii_lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}

/* Typing a letter or digit on a choice moves to the next choice starting with it. */
static te_form_result jump_choice(te_form_field *fl, const char *utf8)
{
    if (fl->nchoices == 0 || fl->choices == nullptr || utf8[0] == '\0' || utf8[1] != '\0' ||
        (unsigned char)utf8[0] >= 0x80) {
        return TE_FORM_NONE;
    }
    char want = ascii_lower(utf8[0]);
    for (size_t k = 1; k <= fl->nchoices; k++) {
        size_t i = (fl->choice + k) % fl->nchoices;
        const char *c = fl->choices[i];
        if (c != nullptr && ascii_lower(c[0]) == want) {
            fl->choice = i;
            return TE_FORM_CHANGED;
        }
    }
    return TE_FORM_NONE;
}

/*
 * Before a cursor move: with Shift, start (or keep) a selection from where the cursor is;
 * without, drop the selection. Returns true when the move is already done: a plain Left or
 * Right with a selection only collapses it to that side, as text editors do.
 */
static bool before_move(te_form_field *fl, uint32_t mods, int dir)
{
    if ((mods & TE_MOD_SHIFT) != 0) {
        if (!fl->sel || fl->anchor == fl->cursor) {
            fl->anchor = fl->cursor;
            fl->sel = true;
        }
        return false;
    }
    size_t a = 0;
    size_t b = 0;
    bool had = field_sel_range(fl, &a, &b);
    fl->sel = false;
    if (had && dir != 0) {
        fl->cursor = dir < 0 ? a : b;
        return true;
    }
    return false;
}

te_form_result form_key(te_form *f, te_key key, uint32_t mods)
{
    if (!f->open) {
        return TE_FORM_NONE;
    }
    te_form_field *fl = f->focus >= 0 && (size_t)f->focus < f->n ? &f->f[f->focus] : nullptr;
    bool ml = fl != nullptr && fl->kind == TE_FIELD_MULTILINE;
    bool text = fl != nullptr && (fl->kind == TE_FIELD_TEXT || fl->kind == TE_FIELD_NUMBER || fl->kind == TE_FIELD_SECRET || ml);
    switch (key) {
    case TE_KEY_ESCAPE:
        f->open = false;
        return TE_FORM_CANCEL;
    case TE_KEY_ENTER:
        if (ml && (mods & (TE_MOD_CTRL | TE_MOD_SUPER)) == 0) {
            return field_insert(fl, "\n") ? TE_FORM_CHANGED : TE_FORM_NONE;
        }
        if ((size_t)f->focus == f->n + 1) {
            f->open = false;
            return TE_FORM_CANCEL;
        }
        return TE_FORM_SUBMIT;   /* the caller validates and closes */
    case TE_KEY_TAB:
        move_focus(f, (mods & TE_MOD_SHIFT) != 0 ? -1 : 1);
        return TE_FORM_NONE;
    case TE_KEY_UP:
    case TE_KEY_DOWN: {
        int dir = key == TE_KEY_UP ? -1 : 1;
        if (ml) {
            (void)before_move(fl, mods, 0);
            if (field_move_line(fl, dir)) return TE_FORM_NONE;
            if ((mods & TE_MOD_SHIFT) != 0) {   /* Shift past the first or last line: to its end */
                fl->cursor = dir < 0 ? 0 : strlen(fl->value);
                return TE_FORM_NONE;
            }
        }
        move_focus(f, dir);
        return TE_FORM_NONE;
    }
    case TE_KEY_LEFT:
        if (text) {
            if (!before_move(fl, mods, -1)) field_move(fl, -1);
            return TE_FORM_NONE;
        }
        if (fl != nullptr) {
            return cycle_choice(fl, -1);
        }
        if ((size_t)f->focus == f->n + 1) f->focus = (int)f->n;
        return TE_FORM_NONE;
    case TE_KEY_RIGHT:
        if (text) {
            if (!before_move(fl, mods, 1)) field_move(fl, 1);
            return TE_FORM_NONE;
        }
        if (fl != nullptr) {
            return cycle_choice(fl, 1);
        }
        if ((size_t)f->focus == f->n) f->focus = (int)f->n + 1;
        return TE_FORM_NONE;
    case TE_KEY_HOME:
        if (text) (void)before_move(fl, mods, 0);
        if (ml) fl->cursor = line_start(fl->value, TE_MIN(fl->cursor, strlen(fl->value)));
        else if (text) fl->cursor = 0;
        return TE_FORM_NONE;
    case TE_KEY_END:
        if (text) (void)before_move(fl, mods, 0);
        if (ml) {
            size_t c0 = TE_MIN(fl->cursor, strlen(fl->value));
            fl->cursor = c0 + strcspn(fl->value + c0, "\n");
        } else if (text) {
            fl->cursor = strlen(fl->value);
        }
        return TE_FORM_NONE;
    case TE_KEY_BACKSPACE:
        if (text) {
            field_backspace(fl);
            return TE_FORM_CHANGED;
        }
        return TE_FORM_NONE;
    case TE_KEY_DELETE:
        if (text) {
            field_delete(fl);
            return TE_FORM_CHANGED;
        }
        return TE_FORM_NONE;
    case TE_KEY_CHAR:   /* printable keys (and Space for choices) arrive as text events */
    default:
        return TE_FORM_NONE;
    }
}

te_form_result form_text(te_form *f, const char *utf8)
{
    if (!f->open || utf8 == nullptr) {
        return TE_FORM_NONE;
    }
    te_form_field *fl = f->focus >= 0 && (size_t)f->focus < f->n ? &f->f[f->focus] : nullptr;
    if (fl == nullptr) {
        return TE_FORM_NONE;
    }
    if (fl->kind == TE_FIELD_CHOICE || fl->kind == TE_FIELD_CHECK) {
        if (strcmp(utf8, " ") == 0) {
            return cycle_choice(fl, 1);
        }
        return fl->kind == TE_FIELD_CHOICE ? jump_choice(fl, utf8) : TE_FORM_NONE;
    }
    return field_insert(fl, utf8) ? TE_FORM_CHANGED : TE_FORM_NONE;
}

/* ------------------------------------------------------------------------- */
/* Layout and drawing */

static size_t label_cols(const te_form *f)
{
    size_t m = 0;
    for (size_t i = 0; i < f->n; i++) {
        m = TE_MAX(m, ui_text_cols(f->f[i].label));
    }
    return m;
}

/* Where the next wrapped line of msg ends (bytes), using the same rule as drawing. */
static size_t wrap_take(const char *s, size_t cols)
{
    size_t nl = strcspn(s, "\n");
    size_t fit = ui_text_fit(s, cols);
    if (fit < nl && s[fit] != ' ') {
        size_t sp = fit;
        while (sp > 0 && s[sp] != ' ') sp--;
        if (sp > 0) fit = sp;   /* break at a space, not inside a word */
    }
    size_t take = nl < fit ? nl : fit;
    if (take == 0 && *s != '\n' && *s != '\0') {
        take = 1;   /* a character wider than the line: take it anyway */
    }
    return take;
}

/* Number of message lines when wrapped at cols. */
static size_t wrap_lines(const char *msg, size_t cols)
{
    if (msg[0] == '\0' || cols == 0) {
        return 0;
    }
    size_t lines = 0;
    const char *s = msg;
    while (*s != '\0') {
        s += wrap_take(s, cols);
        if (*s == '\n' || *s == ' ') s++;
        lines++;
    }
    return lines;
}

static size_t visible_fields(const te_form *f)
{
    size_t v = 0;
    for (size_t i = 0; i < f->n; i++) {
        v += !f->f[i].hidden;
    }
    return v;
}

/* Extra height of multi-line fields over one row each. */
static float ml_extra(const te_form *f, const te_painter *p)
{
    float e = 0.0f;
    for (size_t i = 0; i < f->n; i++) {
        if (!f->f[i].hidden && f->f[i].kind == TE_FIELD_MULTILINE) {
            e += (float)(TE_FORM_ML_ROWS - 1) * p->cell_h * 1.15f;
        }
    }
    return e;
}

static float field_h(const te_form *f, const te_painter *p, const te_form_field *fl)
{
    return ROW_H(f, p) + (fl->kind == TE_FIELD_MULTILINE ? (float)(TE_FORM_ML_ROWS - 1) * p->cell_h * 1.15f : 0.0f);
}

void form_layout(te_form *f, const te_painter *p, float win_w, float win_h)
{
    float maxw = win_w - 2.0f * p->cell_w;
    float w = p->cell_w * 70.0f;
    f->w = w < maxw ? w : maxw;
    size_t inner = (size_t)((f->w - 2.0f * PAD(p)) / p->cell_w);
    float fixed = p->cell_h * 2.4f;                               /* title */
    fixed += (float)wrap_lines(f->message, inner) * p->cell_h * 1.2f;
    fixed += f->error[0] != '\0' ? (float)wrap_lines(f->error, inner) * p->cell_h * 1.2f + p->cell_h * 0.4f : 0.0f;
    fixed += p->cell_h * 3.0f;                                    /* buttons */
    fixed += ml_extra(f, p);
    /* Rows shrink (down to 1.25 lines) before the dialog would overflow the window. */
    size_t nf = visible_fields(f);
    f->row_h = p->cell_h * 1.7f;
    if (nf > 0 && fixed + (float)nf * f->row_h > win_h - p->cell_h) {
        float fit = (win_h - p->cell_h - fixed) / (float)nf;
        f->row_h = TE_MAX(fit, p->cell_h * 1.25f);
    }
    float h = fixed + (float)nf * f->row_h;   /* f->row_h feeds ROW_H, so field_h agrees */
    f->h = h < win_h - p->cell_h ? h : win_h - p->cell_h;
    f->x = (win_w - f->w) / 2.0f;
    f->y = (win_h - f->h) / 2.0f;
    if (f->y < 0.0f) f->y = 0.0f;
}

/* Geometry of the field rows and buttons, shared by drawing and clicking. */
typedef struct form_geo {
    float fields_top;
    float label_w;
    float btn_y, btn_h, ok_x, ok_w, cancel_x, cancel_w;
} form_geo;

static form_geo geometry(const te_form *f, const te_painter *p)
{
    form_geo g = { 0 };
    size_t inner = (size_t)((f->w - 2.0f * PAD(p)) / p->cell_w);
    g.fields_top = f->y + p->cell_h * 2.4f + (float)wrap_lines(f->message, inner) * p->cell_h * 1.2f;
    g.label_w = (float)(label_cols(f) + 2) * p->cell_w;
    g.btn_h = p->cell_h * 1.6f;
    g.btn_y = f->y + f->h - g.btn_h - p->cell_h * 0.7f;
    g.cancel_w = (float)(ui_text_cols("Cancel") + 4) * p->cell_w;
    g.ok_w = (float)(ui_text_cols(f->ok_label) + 4) * p->cell_w;
    g.cancel_x = f->x + f->w - PAD(p) - g.cancel_w;
    g.ok_x = g.cancel_x - p->cell_w - g.ok_w;
    return g;
}

/* First line shown in a multi-line field: the cursor's line stays within the window. */
static size_t ml_first_line(const te_form_field *fl)
{
    size_t cl = 0;
    size_t lim = TE_MIN(fl->cursor, strlen(fl->value));
    for (size_t i = 0; i < lim; i++) cl += fl->value[i] == '\n';
    return cl + 1 > TE_FORM_ML_ROWS ? cl + 1 - TE_FORM_ML_ROWS : 0;
}

static bool text_kind(const te_form_field *fl)
{
    return fl->kind == TE_FIELD_TEXT || fl->kind == TE_FIELD_NUMBER || fl->kind == TE_FIELD_SECRET ||
           fl->kind == TE_FIELD_MULTILINE;
}

/* Byte offset in fl nearest to (x, y), for a field whose row starts at top. */
static size_t pos_at(const te_form *f, const te_painter *p, const te_form_field *fl, float top, float x, float y)
{
    form_geo g = geometry(f, p);
    float fx = f->x + PAD(p) + g.label_w;
    size_t want = x > fx ? (size_t)((x - fx) / p->cell_w) : 0;
    if (fl->kind == TE_FIELD_MULTILINE) {
        float dy = y - top;
        size_t line = dy > 0.0f ? (size_t)(dy / (p->cell_h * 1.15f)) : 0;
        size_t first = ml_first_line(fl);
        size_t ls = 0;
        for (size_t k = 0; k < first + line; k++) {
            size_t le = ls + strcspn(fl->value + ls, "\n");
            if (fl->value[le] == '\0') {
                /* Below the last line: its end. */
                return dy > 0.0f ? le : ls;
            }
            ls = le + 1;
        }
        return line_at_col(fl->value, ls, want);
    }
    return ui_text_fit(fl->value, want);
}

/* Top of field i's row. */
static float field_top(const te_form *f, const te_painter *p, size_t i)
{
    float top = geometry(f, p).fields_top;
    for (size_t k = 0; k < i && k < f->n; k++) {
        if (!f->f[k].hidden) {
            top += field_h(f, p, &f->f[k]);
        }
    }
    return top;
}

te_form_result form_click(te_form *f, float x, float y, const te_painter *p)
{
    return form_press(f, x, y, p, 0);
}

te_form_result form_press(te_form *f, float x, float y, const te_painter *p, uint32_t mods)
{
    f->dragging = false;
    if (!f->open) {
        return TE_FORM_NONE;
    }
    if (x < f->x || x >= f->x + f->w || y < f->y || y >= f->y + f->h) {
        return TE_FORM_NONE;   /* clicks outside a dialog do nothing: it is modal */
    }
    form_geo g = geometry(f, p);
    if (y >= g.btn_y && y < g.btn_y + g.btn_h) {
        if (x >= g.ok_x && x < g.ok_x + g.ok_w) {
            f->focus = (int)f->n;
            return TE_FORM_SUBMIT;
        }
        if (x >= g.cancel_x && x < g.cancel_x + g.cancel_w) {
            f->open = false;
            return TE_FORM_CANCEL;
        }
        return TE_FORM_NONE;
    }
    float top = g.fields_top;
    for (size_t i = 0; i < f->n; i++) {
        te_form_field *fl = &f->f[i];
        if (fl->hidden) {
            continue;
        }
        if (y >= top && y < top + field_h(f, p, fl)) {
            bool was_focused = f->focus == (int)i;
            f->focus = (int)i;
            float fx = f->x + PAD(p) + g.label_w;
            if (fl->kind == TE_FIELD_CHOICE || fl->kind == TE_FIELD_CHECK) {
                /* Left half of a choice steps back, right half forward. */
                float mid = fx + (f->x + f->w - PAD(p) - fx) / 2.0f;
                return cycle_choice(fl, fl->kind == TE_FIELD_CHOICE && x < mid ? -1 : 1);
            }
            /* Put the text cursor near the click; Shift+click extends the selection. */
            size_t pos = pos_at(f, p, fl, top, x, y);
            if ((mods & TE_MOD_SHIFT) != 0 && was_focused) {
                if (!fl->sel || fl->anchor == fl->cursor) fl->anchor = fl->cursor;
            } else {
                fl->anchor = pos;
            }
            fl->cursor = pos;
            fl->sel = true;
            f->dragging = true;
            return TE_FORM_NONE;
        }
        top += field_h(f, p, fl);
    }
    return TE_FORM_NONE;
}

bool form_drag(te_form *f, float x, float y, const te_painter *p)
{
    if (!f->open || !f->dragging || f->focus < 0 || (size_t)f->focus >= f->n) {
        return false;
    }
    te_form_field *fl = &f->f[f->focus];
    if (!text_kind(fl)) {
        return false;
    }
    size_t pos = pos_at(f, p, fl, field_top(f, p, (size_t)f->focus), x, y);
    if (pos == fl->cursor) {
        return false;
    }
    if (!fl->sel) {
        fl->anchor = fl->cursor;
        fl->sel = true;
    }
    fl->cursor = pos;
    return true;
}

void form_release(te_form *f)
{
    f->dragging = false;
}

void form_select_all(te_form *f)
{
    if (f->focus < 0 || (size_t)f->focus >= f->n || !text_kind(&f->f[f->focus])) {
        return;
    }
    te_form_field *fl = &f->f[f->focus];
    fl->anchor = 0;
    fl->cursor = strlen(fl->value);
    fl->sel = true;
}

bool form_selection(const te_form *f, char *out, size_t outsz)
{
    if (outsz == 0 || f->focus < 0 || (size_t)f->focus >= f->n) {
        return false;
    }
    const te_form_field *fl = &f->f[f->focus];
    size_t a = 0;
    size_t b = 0;
    if (!text_kind(fl) || fl->kind == TE_FIELD_SECRET || !field_sel_range(fl, &a, &b)) {
        return false;   /* a password is never copied */
    }
    return str_copy_n(out, outsz, fl->value + a, b - a) == TE_OK;
}

bool form_delete_selection(te_form *f)
{
    if (f->focus < 0 || (size_t)f->focus >= f->n || !text_kind(&f->f[f->focus])) {
        return false;
    }
    return delete_sel(&f->f[f->focus]);
}

int form_field_at(const te_form *f, float x, float y, const te_painter *p)
{
    if (!f->open || x < f->x || x >= f->x + f->w || y < f->y || y >= f->y + f->h) {
        return -1;
    }
    form_geo g = geometry(f, p);
    float fx = f->x + PAD(p) + g.label_w;
    float top = g.fields_top;
    for (size_t i = 0; i < f->n; i++) {
        const te_form_field *fl = &f->f[i];
        if (fl->hidden) {
            continue;
        }
        float h = field_h(f, p, fl);
        if (y >= top && y < top + h) {
            bool text = fl->kind == TE_FIELD_TEXT || fl->kind == TE_FIELD_NUMBER || fl->kind == TE_FIELD_SECRET ||
                        fl->kind == TE_FIELD_MULTILINE;
            return text && x >= fx ? (int)i : -1;
        }
        top += h;
    }
    return -1;
}

static void draw_wrapped(const te_painter *p, float x, float y, const char *msg, size_t cols, uint32_t rgb)
{
    char line[512] = { 0 };
    const char *s = msg;
    while (*s != '\0') {
        size_t take = wrap_take(s, cols);
        if (str_copy_n(line, sizeof line, s, take) == TE_OK) {
            ui_text(p, TE_LAYER_OVERLAY, x, y, line, cols, rgb, false);
        }
        s += take;
        if (*s == '\n' || *s == ' ') s++;
        y += p->cell_h * 1.2f;
    }
}

/*
 * Shade the part of the selection [sa, sb) that falls on one shown line of value, which
 * shows bytes [from, to) starting at x. A selected line break shows as one extra cell.
 */
static void draw_sel(const te_painter *p, float x, float y, const char *value, size_t from, size_t to, size_t sa,
                     size_t sb, size_t cols, bool has_newline, uint32_t rgb)
{
    size_t a = sa > from ? sa : from;
    size_t b = sb < to ? sb : to;
    bool nl = has_newline && sb > to && sa <= to;
    if (a > b || (a == b && !nl)) {
        return;
    }
    size_t c0 = col_of(value, from, a);
    size_t c1 = col_of(value, from, b) + (nl ? 1u : 0u);
    if (c0 >= cols) {
        return;
    }
    if (c1 > cols) c1 = cols;
    ui_rect(p, TE_LAYER_OVERLAY, x + (float)c0 * p->cell_w, y, (float)(c1 - c0) * p->cell_w, p->cell_h, rgb, 1.0f);
}

void form_draw(const te_form *f, const te_painter *p, const te_ui_colors *c)
{
    if (!f->open) {
        return;
    }
    float s = p->scale > 0.0f ? p->scale : 1.0f;
    ui_rect(p, TE_LAYER_OVERLAY, f->x + 4.0f * s, f->y + 6.0f * s, f->w, f->h, 0x000000, 0.4f);
    ui_rect(p, TE_LAYER_OVERLAY, f->x, f->y, f->w, f->h, c->bg, 1.0f);
    ui_frame(p, TE_LAYER_OVERLAY, f->x, f->y, f->w, f->h, c->border);
    ui_rect(p, TE_LAYER_OVERLAY, f->x, f->y, f->w, 2.0f * s, f->danger ? c->danger : c->accent, 1.0f);
    size_t inner = (size_t)((f->w - 2.0f * PAD(p)) / p->cell_w);
    ui_text(p, TE_LAYER_OVERLAY, f->x + PAD(p), f->y + p->cell_h * 0.8f, f->title, inner, c->fg, true);
    draw_wrapped(p, f->x + PAD(p), f->y + p->cell_h * 2.4f, f->message, inner, c->fg);

    form_geo g = geometry(f, p);
    float top = g.fields_top;
    float fx = f->x + PAD(p) + g.label_w;
    float fw = f->x + f->w - PAD(p) - fx;
    size_t fcols = fw > p->cell_w * 2.0f ? (size_t)(fw / p->cell_w) - 1 : 1;
    for (size_t i = 0; i < f->n; i++) {
        const te_form_field *fl = &f->f[i];
        if (fl->hidden) {
            continue;
        }
        bool foc = (int)i == f->focus;
        float fh = field_h(f, p, fl);
        float ty = fl->kind == TE_FIELD_MULTILINE ? top + p->cell_h * 0.35f : top + (ROW_H(f, p) - p->cell_h) / 2.0f;
        ui_text(p, TE_LAYER_OVERLAY, f->x + PAD(p), ty, fl->label, (size_t)(g.label_w / p->cell_w), foc ? c->fg : c->muted, false);
        float by = top + p->cell_h * 0.15f;
        float bh = fh - p->cell_h * 0.3f;
        ui_rect(p, TE_LAYER_OVERLAY, fx, by, fw, bh, c->bg_alt, 1.0f);
        if (foc) {
            ui_frame(p, TE_LAYER_OVERLAY, fx, by, fw, bh, c->accent);
        }
        float tx = fx + p->cell_w * 0.5f;
        switch (fl->kind) {
        case TE_FIELD_SECRET: {
            /* One bullet per character, never the text itself. */
            size_t chars = 0;
            for (const char *v = fl->value; *v != '\0'; v++) chars += !is_cont(*v);
            char dots[3 * 64 + 1] = { 0 };
            size_t shown = TE_MIN(chars, TE_MIN(fcols > 1 ? fcols - 1 : 1, (size_t)64));
            for (size_t k = 0; k < shown; k++) memcpy(dots + 3 * k, "\xe2\x80\xa2", 3);
            ui_text(p, TE_LAYER_OVERLAY, tx, ty, dots, fcols, c->fg, false);
            if (foc) {
                ui_rect(p, TE_LAYER_OVERLAY, tx + (float)shown * p->cell_w, ty, 2.0f * s, p->cell_h, c->accent, 1.0f);
            }
            break;
        }
        case TE_FIELD_TEXT:
        case TE_FIELD_NUMBER: {
            if (fl->value[0] == '\0' && !foc) {
                ui_text(p, TE_LAYER_OVERLAY, tx, ty, fl->placeholder, fcols, c->muted, false);
                break;
            }
            /* Scroll so the cursor stays visible. */
            char before[TE_FORM_VALUE_MAX] = { 0 };
            (void)str_copy_n(before, sizeof before, fl->value, fl->cursor);
            size_t ccol = ui_text_cols(before);
            const char *shown = fl->value;
            size_t skip_cols = ccol + 1 > fcols ? ccol + 1 - fcols : 0;
            while (skip_cols > 0 && *shown != '\0') {
                size_t one = ui_text_fit(shown, 1);
                if (one == 0) one = 1;
                shown += one;
                skip_cols--;
                ccol--;
            }
            size_t sa = 0;
            size_t sb = 0;
            if (foc && field_sel_range(fl, &sa, &sb)) {
                draw_sel(p, tx, ty, fl->value, (size_t)(shown - fl->value), strlen(fl->value), sa, sb, fcols, false,
                         c->sel_bg);
            }
            ui_text(p, TE_LAYER_OVERLAY, tx, ty, shown, fcols, c->fg, false);
            if (foc) {
                ui_rect(p, TE_LAYER_OVERLAY, tx + (float)ccol * p->cell_w, ty, 2.0f * s, p->cell_h, c->accent, 1.0f);
            }
            break;
        }
        case TE_FIELD_CHOICE: {
            const char *v = fl->nchoices > 0 && fl->choices != nullptr ? fl->choices[fl->choice] : "";
            ui_text(p, TE_LAYER_OVERLAY, tx, ty, "\xe2\x97\x82", 1, foc ? c->accent : c->muted, false);   /* ◂ */
            float vx = tx + p->cell_w * 2.0f;
            size_t vcols = fcols > 4 ? fcols - 4 : 1;
            if (fl->icons && fl->choice >= fl->icon_skip && vcols > 4) {
                float sz = p->cell_h * 0.9f;
                ui_icon(p, TE_LAYER_OVERLAY, vx, ty + (p->cell_h - sz) / 2.0f, sz, (int)(fl->choice - fl->icon_skip),
                        c->fg);
                vx += p->cell_w * 3.0f;
                vcols -= 3;
            }
            ui_text(p, TE_LAYER_OVERLAY, vx, ty, v, vcols, c->fg, false);
            ui_text(p, TE_LAYER_OVERLAY, fx + fw - p->cell_w * 1.5f, ty, "\xe2\x96\xb8", 1, foc ? c->accent : c->muted, false); /* ▸ */
            break;
        }
        case TE_FIELD_CHECK:
            ui_text(p, TE_LAYER_OVERLAY, tx, ty, fl->checked ? "[x] Yes" : "[ ] No", fcols, c->fg, false);
            break;
        case TE_FIELD_MULTILINE: {
            if (fl->value[0] == '\0' && !foc) {
                ui_text(p, TE_LAYER_OVERLAY, tx, ty, fl->placeholder, fcols, c->muted, false);
                break;
            }
            size_t first = ml_first_line(fl);
            size_t lim = TE_MIN(fl->cursor, strlen(fl->value));
            size_t cur_line = 0;
            for (size_t k = 0; k < lim; k++) cur_line += fl->value[k] == '\n';
            const char *v = fl->value;
            size_t ln = 0;
            size_t sa = 0;
            size_t sb = 0;
            bool has_sel = foc && field_sel_range(fl, &sa, &sb);
            for (;;) {
                size_t len = strcspn(v, "\n");
                if (ln >= first && ln < first + TE_FORM_ML_ROWS) {
                    char line[TE_FORM_VALUE_MAX] = { 0 };
                    (void)str_copy_n(line, sizeof line, v, len);
                    float ly = ty + (float)(ln - first) * p->cell_h * 1.15f;
                    if (has_sel) {
                        size_t ls = (size_t)(v - fl->value);
                        draw_sel(p, tx, ly, fl->value, ls, ls + len, sa, sb, fcols, v[len] == '\n', c->sel_bg);
                    }
                    ui_text(p, TE_LAYER_OVERLAY, tx, ly, line, fcols, c->fg, false);
                    if (foc && ln == cur_line) {
                        size_t cc = col_of(fl->value, (size_t)(v - fl->value), lim);
                        if (cc >= fcols) cc = fcols - 1;
                        ui_rect(p, TE_LAYER_OVERLAY, tx + (float)cc * p->cell_w, ly, 2.0f * s, p->cell_h, c->accent, 1.0f);
                    }
                }
                if (v[len] == '\0') break;
                v += len + 1;
                ln++;
            }
            break;
        }
        default:
            break;
        }
        top += fh;
    }
    if (f->error[0] != '\0') {
        draw_wrapped(p, f->x + PAD(p), top + p->cell_h * 0.3f, f->error, inner, c->danger);
    }
    /* Buttons */
    bool ok_foc = (size_t)f->focus == f->n;
    bool cancel_foc = (size_t)f->focus == f->n + 1;
    uint32_t okbg = f->danger ? c->danger : c->accent;
    ui_rect(p, TE_LAYER_OVERLAY, g.ok_x, g.btn_y, g.ok_w, g.btn_h, okbg, ok_foc ? 1.0f : 0.85f);
    if (ok_foc) {
        ui_frame(p, TE_LAYER_OVERLAY, g.ok_x - 2.0f * s, g.btn_y - 2.0f * s, g.ok_w + 4.0f * s, g.btn_h + 4.0f * s, c->fg);
    }
    float bty = g.btn_y + (g.btn_h - p->cell_h) / 2.0f;
    ui_text(p, TE_LAYER_OVERLAY, g.ok_x + p->cell_w * 2.0f, bty, f->ok_label, 20, c->bg, true);
    ui_rect(p, TE_LAYER_OVERLAY, g.cancel_x, g.btn_y, g.cancel_w, g.btn_h, c->bg_alt, 1.0f);
    ui_frame(p, TE_LAYER_OVERLAY, g.cancel_x, g.btn_y, g.cancel_w, g.btn_h, cancel_foc ? c->fg : c->border);
    ui_text(p, TE_LAYER_OVERLAY, g.cancel_x + p->cell_w * 2.0f, bty, "Cancel", 6, c->fg, false);
}
