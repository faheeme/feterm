/*
 * Tests for command snippets: validation, the file format, placeholders, the
 * on-disk store, the multi-line form field and the Snippets tab (sending,
 * confirmation before sending to several panes, right-click only opens a
 * menu). Included by test_core.c after test_sessions.inc.
 */
#include "sessions/snippet.h"
#include "ui/snippets.h"

static void test_snippet_rules(void)
{
    CHECK(snippet_name_valid("show bgp"));
    CHECK(!snippet_name_valid("a:b") && !snippet_name_valid("what?") && !snippet_name_valid("x|y"));
    CHECK(!snippet_name_valid("CON") && !snippet_name_valid("nul.txt") && !snippet_name_valid("com1"));
    CHECK(snippet_name_valid("console") && snippet_name_valid("COM") && snippet_name_valid("comX"));
    CHECK(!snippet_name_valid("dot.") && !snippet_name_valid(".hidden") && !snippet_name_valid("a/b"));

    CHECK(snippet_command_valid("show ip bgp"));
    CHECK(snippet_command_valid("conf t\n interface Gi1\n\tshutdown"));
    CHECK(!snippet_command_valid("") && !snippet_command_valid(" \n \t"));
    CHECK(!snippet_command_valid("show\x1b[31m") && !snippet_command_valid("bad \xc3"));
    char big[TE_SNIP_CMD_MAX + 8] = { 0 };
    memset(big, 'a', TE_SNIP_CMD_MAX + 1);
    CHECK(!snippet_command_valid(big));
    char many[200] = { 0 };
    for (int i = 0; i < 65; i++) (void)str_append(many, sizeof many, "a\n");
    CHECK(!snippet_command_valid(many));   /* 66 lines */

    /* Round trip through the file format, including empty lines in the middle. */
    te_snippet s;
    snippet_defaults(&s);
    CHECK(s.enter);
    (void)str_copy(s.name, sizeof s.name, "bgp");
    (void)str_copy(s.description, sizeof s.description, "BGP for a prefix");
    (void)str_copy(s.command, sizeof s.command, "show ip bgp {prefix}\n\nshow ip route {prefix} ; # not a comment");
    s.enter = false;
    char text[TE_SNIP_FILE_MAX] = { 0 };
    CHECK(snippet_serialize(&s, text, sizeof text) == TE_OK);
    CHECK(strstr(text, "command = show ip bgp {prefix}\ncommand = \ncommand = show ip route") != nullptr);
    te_snippet r;
    snippet_defaults(&r);
    const char *p = text;
    while (*p != '\0') {
        char line[512] = { 0 };
        size_t len = strcspn(p, "\n");
        CHECK(str_copy_n(line, sizeof line, p, len) == TE_OK);
        char *eq = strchr(line, '=');
        if (eq != nullptr) {
            *eq = '\0';
            CHECK(snippet_parse_kv(&r, "snippet", str_trim(line), str_trim(eq + 1)) == TE_OK);
        }
        p += len + (p[len] == '\n');
    }
    CHECK(strcmp(r.command, s.command) == 0 && strcmp(r.description, s.description) == 0 && !r.enter);
    CHECK(snippet_parse_kv(&r, "snippet", "command", "bad\x1b") == TE_ERR_PARSE);
    CHECK(snippet_parse_kv(&r, "snippet", "enter", "maybe") == TE_ERR_PARSE);
    CHECK(snippet_parse_kv(&r, "other", "command", "ignored") == TE_OK);

    /* Placeholders: order of first use, duplicates once, {{ }} literal, bad names ignored. */
    char names[TE_SNIP_VARS_MAX][TE_SNIP_VAR_MAX + 1] = { { 0 } };
    size_t n = snippet_vars("int {if}\n desc {{lit}} {if} {vlan_id} {bad name} {}", names, TE_SNIP_VARS_MAX);
    CHECK(n == 2 && strcmp(names[0], "if") == 0 && strcmp(names[1], "vlan_id") == 0);
    const char *vals[] = { "Gi1/0/1", "20\r\nreload\x1b" };
    char out[256] = { 0 };
    CHECK(snippet_expand("int {if}\n desc {{lit}} {if} {vlan_id} {other}", names, vals, n, out, sizeof out) == TE_OK);
    CHECK(strcmp(out, "int Gi1/0/1\n desc {lit} Gi1/0/1 20reload {other}") == 0);   /* no injected line */
    char tiny[8] = { 0 };
    CHECK(snippet_expand("int {if}", names, vals, n, tiny, sizeof tiny) == TE_ERR_TRUNC && tiny[0] == '\0');
    char many_vars[400] = { 0 };
    for (int i = 0; i < 20; i++) {
        char v[16] = { 0 };
        (void)str_fmt(v, sizeof v, "{v%d} ", i);
        (void)str_append(many_vars, sizeof many_vars, v);
    }
    CHECK(snippet_vars(many_vars, names, TE_SNIP_VARS_MAX) == TE_SNIP_VARS_MAX);
    char first[8] = { 0 };
    snippet_first_line("abc\xc3\xa9xyz\nnext", first, 6);   /* cut before the é, not inside it */
    CHECK(strcmp(first, "abc") == 0 || strcmp(first, "abc\xc3\xa9") == 0);
    snippet_first_line("one\ntwo", first, sizeof first);
    CHECK(strcmp(first, "one") == 0);
}

static void test_multiline_field(void)
{
    /* form_wipe on a form never set up: a count past the array is clamped, not trusted. */
    static te_form junk;
    memset(&junk, 0, sizeof junk);
    junk.n = TE_FORM_MAX_FIELDS + 5;
    form_wipe(&junk);
    form_init(&junk, 1, "t", "OK");
    CHECK(junk.n == 0 && junk.open);

    static te_form f;
    memset(&f, 0, sizeof f);
    form_init(&f, 1, "Edit", "Save");
    te_form_field *fl = form_add(&f, 1, TE_FIELD_MULTILINE, "Command", "");
    te_form_field *one = form_add(&f, 2, TE_FIELD_TEXT, "Name", "");
    CHECK(fl != nullptr && one != nullptr && fl->maxlen == TE_FORM_VALUE_MAX - 1 && one->maxlen == TE_FORM_LINE_MAX);
    f.focus = 0;
    CHECK(form_text(&f, "conf t") == TE_FORM_CHANGED);
    CHECK(form_key(&f, TE_KEY_ENTER, 0) == TE_FORM_CHANGED);            /* a new line, not submit */
    CHECK(form_text(&f, "int Gi1\r\n shut\rend") == TE_FORM_CHANGED); /* pasted CR LF and CR */
    CHECK(strcmp(fl->value, "conf t\nint Gi1\n shut\nend") == 0);
    CHECK(field_move_line(fl, -1) && field_move_line(fl, -1));
    CHECK(fl->cursor == 7 + 3);                                         /* column 3 of "int Gi1" */
    CHECK(form_key(&f, TE_KEY_HOME, 0) == TE_FORM_NONE && fl->cursor == 7);
    CHECK(form_key(&f, TE_KEY_END, 0) == TE_FORM_NONE && fl->cursor == 14);
    CHECK(form_key(&f, TE_KEY_UP, 0) == TE_FORM_NONE && f.focus == 0);  /* line up, stays in the field */
    CHECK(form_key(&f, TE_KEY_UP, 0) == TE_FORM_NONE && f.focus != 0);  /* first line: focus moves */
    f.focus = 0;
    CHECK(form_key(&f, TE_KEY_ENTER, TE_MOD_CTRL) == TE_FORM_SUBMIT);
    CHECK(form_key(&f, TE_KEY_ENTER, TE_MOD_SUPER) == TE_FORM_SUBMIT);
    f.focus = 1;
    CHECK(form_text(&f, "a\nb") == TE_FORM_CHANGED && strcmp(one->value, "ab") == 0);   /* single line drops \n */
    CHECK(form_key(&f, TE_KEY_ENTER, 0) == TE_FORM_SUBMIT);

    /* A pasted block lands whole at the cursor, CR LF and tabs included. */
    fl->value[0] = '\0';
    fl->cursor = 0;
    f.focus = 0;
    CHECK(form_text(&f, "conf t\r\ninterface Gi1/0/1\r\n\tdescription uplink\r\nend") == TE_FORM_CHANGED);
    CHECK(strcmp(fl->value, "conf t\ninterface Gi1/0/1\n\tdescription uplink\nend") == 0);

    /* The text field under a point: both fields are found; labels and buttons are not fields. */
    te_painter p = { .cell_w = 8.0f, .cell_h = 16.0f, .scale = 1.0f };
    form_layout(&f, &p, 1200.0f, 700.0f);
    bool saw[2] = { false, false };
    for (float y = f.y; y < f.y + f.h; y += 2.0f) {
        int i = form_field_at(&f, f.x + f.w - 20.0f, y, &p);
        CHECK(i >= -1 && i <= 1);
        if (i >= 0) saw[i] = true;
        CHECK(form_field_at(&f, f.x + 4.0f, y, &p) == -1);
    }
    CHECK(saw[0] && saw[1]);
    CHECK(form_field_at(&f, f.x + f.w - 20.0f, f.y + f.h - 8.0f, &p) == -1);   /* the button row */
    CHECK(form_field_at(&f, f.x - 5.0f, f.y + 50.0f, &p) == -1);               /* outside */

    /* Selection: Ctrl+A then typing replaces everything; Shift+arrows select; Backspace removes. */
    f.focus = 0;
    char sel[TE_FORM_VALUE_MAX] = { 0 };
    form_select_all(&f);
    CHECK(form_selection(&f, sel, sizeof sel) && strcmp(sel, fl->value) == 0);
    CHECK(form_text(&f, "show ver") == TE_FORM_CHANGED && strcmp(fl->value, "show ver") == 0);
    CHECK(!form_selection(&f, sel, sizeof sel));                                  /* nothing selected now */
    (void)form_key(&f, TE_KEY_HOME, 0);
    (void)form_key(&f, TE_KEY_RIGHT, TE_MOD_SHIFT);
    (void)form_key(&f, TE_KEY_RIGHT, TE_MOD_SHIFT);
    (void)form_key(&f, TE_KEY_RIGHT, TE_MOD_SHIFT);
    (void)form_key(&f, TE_KEY_RIGHT, TE_MOD_SHIFT);
    CHECK(form_selection(&f, sel, sizeof sel) && strcmp(sel, "show") == 0);
    CHECK(form_key(&f, TE_KEY_BACKSPACE, 0) == TE_FORM_CHANGED && strcmp(fl->value, " ver") == 0 && fl->cursor == 0);
    /* Shift+Down across lines, then a plain Left collapses to the start. */
    fl->value[0] = '\0';
    fl->cursor = 0;
    fl->sel = false;
    CHECK(form_text(&f, "one\ntwo\nthree") == TE_FORM_CHANGED);
    (void)form_key(&f, TE_KEY_UP, 0);
    (void)form_key(&f, TE_KEY_UP, 0);
    (void)form_key(&f, TE_KEY_HOME, 0);
    (void)form_key(&f, TE_KEY_DOWN, TE_MOD_SHIFT);
    CHECK(form_selection(&f, sel, sizeof sel) && strcmp(sel, "one\n") == 0);
    (void)form_key(&f, TE_KEY_END, TE_MOD_SHIFT);
    CHECK(form_selection(&f, sel, sizeof sel) && strcmp(sel, "one\ntwo") == 0);
    CHECK(form_delete_selection(&f) && strcmp(fl->value, "\nthree") == 0);
    CHECK(form_text(&f, "x") == TE_FORM_CHANGED && strcmp(fl->value, "x\nthree") == 0);
    (void)form_key(&f, TE_KEY_LEFT, TE_MOD_SHIFT);
    (void)form_key(&f, TE_KEY_LEFT, 0);                                           /* collapse, no move */
    CHECK(fl->cursor == 0 && !form_selection(&f, sel, sizeof sel));
    /* Too long to fit even after removing the selection: refused whole, nothing lost. */
    fl->maxlen = 9;
    form_select_all(&f);
    CHECK(form_text(&f, "0123456789") == TE_FORM_NONE && strcmp(fl->value, "x\nthree") == 0);
    CHECK(form_text(&f, "012345678") == TE_FORM_CHANGED && strcmp(fl->value, "012345678") == 0);
    fl->maxlen = TE_FORM_VALUE_MAX - 1;

    /* Mouse: press in the box, drag down, release: a selection; a password is never copied. */
    form_layout(&f, &p, 1200.0f, 700.0f);
    fl->value[0] = '\0';
    fl->cursor = 0;
    CHECK(form_text(&f, "alpha\nbravo\ncharlie") == TE_FORM_CHANGED);
    float bx = 0.0f;
    float by = 0.0f;
    for (float y = f.y; y < f.y + f.h && by == 0.0f; y += 1.0f) {
        if (form_field_at(&f, f.x + f.w - 20.0f, y, &p) == 0) by = y + 2.0f;
    }
    for (float x = f.x; x < f.x + f.w && bx == 0.0f; x += 1.0f) {
        if (form_field_at(&f, x, by, &p) == 0) bx = x + 1.0f;
    }
    CHECK(form_press(&f, bx, by, &p, 0) == TE_FORM_NONE && f.dragging && f.focus == 0 && fl->cursor == 0);
    CHECK(form_drag(&f, bx + 8.0f * 3.0f + 2.0f, by + 16.0f * 1.15f, &p));        /* row 2, column 3 */
    form_release(&f);
    CHECK(!f.dragging && form_selection(&f, sel, sizeof sel) && strcmp(sel, "alpha\nbra") == 0);
    CHECK(form_press(&f, bx + 8.0f * 5.0f + 2.0f, by, &p, TE_MOD_SHIFT) == TE_FORM_NONE);   /* Shift+click */
    CHECK(form_selection(&f, sel, sizeof sel) && strcmp(sel, "alpha") == 0);
    te_form_field *pw = form_add(&f, 3, TE_FIELD_SECRET, "Password", "hunter2");
    CHECK(pw != nullptr);
    f.focus = 2;
    form_select_all(&f);
    CHECK(!form_selection(&f, sel, sizeof sel));
}

static size_t g_snip_sends;
static size_t g_snip_panes = 1;
static char g_snip_text[TE_SNIP_SEND_MAX];
static bool g_snip_enter;
static te_snip_scope g_snip_scope;

static size_t snip_send_cb(void *user, const char *text, bool enter, te_snip_scope scope)
{
    (void)user;
    g_snip_sends++;
    (void)str_copy(g_snip_text, sizeof g_snip_text, text);
    g_snip_enter = enter;
    g_snip_scope = scope;
    return scope == TE_SNIP_TO_PANE ? 1 : g_snip_panes;
}

static size_t snip_count_cb(void *user, te_snip_scope scope)
{
    (void)user;
    return scope == TE_SNIP_TO_PANE ? 1 : g_snip_panes;
}

static int snip_index(const te_snippets *sn, const char *folder, const char *name)
{
    return store_find_session(&sn->store, folder, name);
}

static void test_snippet_store_and_tab(void)
{
    char root[512];
    (void)tmp_template(root, sizeof root, "te-snip");
    if (mkdtemp(root) == nullptr) {
        CHECK(false);
        return;
    }
    char sroot[256] = { 0 };
    CHECK(str_fmt(sroot, sizeof sroot, "%s/snippets", root) == TE_OK);

    /* The store: snippets and folders, and a session store refuses snippets (and back). */
    te_store st;
    CHECK(store_open_kind(&st, sroot, TE_STORE_SNIPPETS) == TE_OK && st.kind == TE_STORE_SNIPPETS && st.len == 0);
    CHECK(store_create_folder(&st, "", "Cisco") == TE_OK);
    te_snippet s;
    snippet_defaults(&s);
    (void)str_copy(s.name, sizeof s.name, "bgp sum");
    (void)str_copy(s.folder, sizeof s.folder, "Cisco");
    (void)str_copy(s.command, sizeof s.command, "show ip bgp summary");
    CHECK(store_save_snippet(&st, &s, nullptr, nullptr) == TE_OK);
    CHECK(store_save_snippet(&st, &s, nullptr, nullptr) == TE_ERR_EXISTS);
    te_snippet bad = s;
    (void)str_copy(bad.name, sizeof bad.name, "a:b");
    CHECK(store_save_snippet(&st, &bad, nullptr, nullptr) == TE_ERR_INVAL);
    te_session sess;
    session_defaults(&sess, TE_SESS_SSH);
    (void)str_copy(sess.name, sizeof sess.name, "x");
    (void)str_copy(sess.host, sizeof sess.host, "192.0.2.1");
    CHECK(store_save_session(&st, &sess, nullptr, nullptr) == TE_ERR_INVAL);
    snippet_defaults(&s);
    (void)str_copy(s.name, sizeof s.name, "iface");
    (void)str_copy(s.command, sizeof s.command, "conf t\ninterface {if}\ndescription {desc}");
    CHECK(store_save_snippet(&st, &s, nullptr, nullptr) == TE_OK);
    int si = store_find_session(&st, "Cisco", "bgp sum");
    CHECK(si >= 0 && st.nodes[si].snip != nullptr && st.nodes[si].sess == nullptr &&
          strcmp(st.nodes[si].snip->command, "show ip bgp summary") == 0 && st.nodes[si].snip->enter);
    /* Rename by saving over the old name; move to the top level. */
    te_snippet ren = *st.nodes[si].snip;
    (void)str_copy(ren.name, sizeof ren.name, "bgp summary");
    CHECK(store_save_snippet(&st, &ren, "Cisco", "bgp sum") == TE_OK);
    CHECK(store_find_session(&st, "Cisco", "bgp sum") < 0 && store_find_session(&st, "Cisco", "bgp summary") >= 0);
    CHECK(store_move_session(&st, "Cisco", "bgp summary", "") == TE_OK && store_find_session(&st, "", "bgp summary") >= 0);
    CHECK(store_move_session(&st, "", "bgp summary", "Cisco") == TE_OK);
#ifndef _WIN32
    /* A planted symlink is never followed. */
    char link[600] = { 0 };
    CHECK(str_fmt(link, sizeof link, "%s/evil.ini", sroot) == TE_OK);
    CHECK(symlink("/etc/passwd", link) == 0);
    CHECK(store_reload(&st) == TE_OK && store_find_session(&st, "", "evil") < 0);
    (void)unlink(link);
#endif
    store_close(&st);

    /* The tab. */
    static te_menu menu;
    static te_form form;
    static te_snippets sn;
    memset(&menu, 0, sizeof menu);
    memset(&form, 0, sizeof form);
    te_snippets_host host = { .send = snip_send_cb, .count = snip_count_cb };
    snippets_init(&sn, &menu, &form, sroot, &host);
    CHECK(sn.store_ok && sn.store.len == 3);
    te_painter p = { .cell_w = 8.0f, .cell_h = 16.0f, .scale = 1.0f, .rect = count_rect, .text = count_text };
    snippets_layout(&sn, &p, 0.0f, 25.0f, 279.0f, 675.0f, 1200.0f, 700.0f);
    snippets_rebuild(&sn);
    CHECK(sn.nvis == 2);   /* Cisco (collapsed) and iface */
    snippets_draw(&sn, &p, &(te_ui_colors){ 0 }, true);

    /* Right-click only opens the menu; a single click only selects. */
    float row0 = 25.0f + 16.0f * 1.8f + 16.0f * 0.7f;
    float row1 = row0 + 16.0f * 1.4f;
    g_snip_sends = 0;
    CHECK(snippets_button(&sn, 50.0f, row1, 2, true, 1, 0) && menu.open && g_snip_sends == 0 && !form.open);
    menu_close(&menu);
    CHECK(snippets_button(&sn, 50.0f, row1, 0, true, 1, 0) && g_snip_sends == 0 && !form.open);
    CHECK(sn.sel == snip_index(&sn, "", "iface"));

    /* Enter on a snippet with placeholders asks for them first. */
    CHECK(snippets_key(&sn, TE_KEY_ENTER, 0) && form.open && form.n == 2 && g_snip_sends == 0);
    CHECK(strcmp(form.f[0].label, "if") == 0 && strcmp(form.f[1].label, "desc") == 0);
    (void)str_copy(form.f[0].value, sizeof form.f[0].value, "Gi1/0/1");
    (void)str_copy(form.f[1].value, sizeof form.f[1].value, "uplink");
    snippets_submit(&sn);
    CHECK(!form.open && g_snip_sends == 1 && g_snip_scope == TE_SNIP_TO_PANE && g_snip_enter);
    CHECK(strcmp(g_snip_text, "conf t\ninterface Gi1/0/1\ndescription uplink") == 0);
    /* The values are remembered for the next send. */
    CHECK(snippets_key(&sn, TE_KEY_ENTER, 0) && form.open && strcmp(form.f[0].value, "Gi1/0/1") == 0);
    form.open = false;

    /* Sending to several panes asks first; Cancel sends nothing. */
    g_snip_panes = 3;
    int cisco = store_find_folder(&sn.store, "Cisco");
    CHECK(cisco >= 0);
    sn.store.nodes[cisco].expanded = true;
    snippets_rebuild(&sn);
    int bgp = snip_index(&sn, "Cisco", "bgp summary");
    CHECK(bgp >= 0);
    snippets_send(&sn, bgp, TE_SNIP_TO_ALL);
    CHECK(form.open && form.danger && form.focus == 1 && g_snip_sends == 1);
    CHECK(strstr(form.message, "3 panes") != nullptr);
    form.open = false;
    CHECK(g_snip_sends == 1);
    snippets_send(&sn, bgp, TE_SNIP_TO_TAB);
    snippets_submit(&sn);
    CHECK(!form.open && g_snip_sends == 2 && g_snip_scope == TE_SNIP_TO_TAB &&
          strcmp(g_snip_text, "show ip bgp summary") == 0);
    /* With one pane there is nothing to confirm. */
    g_snip_panes = 1;
    snippets_send(&sn, bgp, TE_SNIP_TO_ALL);
    CHECK(!form.open && g_snip_sends == 3);

    /* New snippet through the dialog; delete asks first. */
    sn.menu_node = -1;
    snippets_menu(&sn, TE_SNIPPETS_MENU_BASE + 8);   /* M_NEW */
    CHECK(form.open && form_get(&form, 4) != nullptr && form_get(&form, 4)->kind == TE_FIELD_MULTILINE);
    (void)str_copy(form_get(&form, 1)->value, TE_FORM_VALUE_MAX, "ver");
    (void)str_copy(form_get(&form, 4)->value, TE_FORM_VALUE_MAX, "show version\n\n");
    snippets_submit(&sn);
    CHECK(!form.open);
    int ver = snip_index(&sn, "", "ver");
    CHECK(ver >= 0 && strcmp(sn.store.nodes[ver].snip->command, "show version") == 0);   /* trailing blank lines dropped */
    snippets_menu(&sn, TE_SNIPPETS_MENU_BASE + 8);
    (void)str_copy(form_get(&form, 1)->value, TE_FORM_VALUE_MAX, "CON");
    (void)str_copy(form_get(&form, 4)->value, TE_FORM_VALUE_MAX, "x");
    snippets_submit(&sn);
    CHECK(form.open && form.error[0] != '\0');   /* a reserved Windows name is refused */
    form.open = false;
    sn.sel = ver;
    CHECK(snippets_key(&sn, TE_KEY_DELETE, 0) && form.open && form.danger && snip_index(&sn, "", "ver") >= 0);
    snippets_submit(&sn);
    CHECK(!form.open && snip_index(&sn, "", "ver") < 0);

    /* Filter by command text; Esc clears it, then gives the keyboard back. */
    snippets_text(&sn, "summary");
    CHECK(sn.nvis == 2 && sn.sel == snip_index(&sn, "Cisco", "bgp summary"));
    CHECK(snippets_key(&sn, TE_KEY_ESCAPE, 0) && sn.filter[0] == '\0');
    CHECK(!snippets_key(&sn, TE_KEY_ESCAPE, 0));

    snippets_destroy(&sn);
    rm_tree(root);
}

static void test_snippets_all(void)
{
    test_snippet_rules();
    test_multiline_field();
    test_snippet_store_and_tab();
}
