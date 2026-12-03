/*
 * Tests for the update check's portable parts: versions, the release JSON,
 * SHA256SUMS, file names and the saved state. Included by test_core.c.
 */
#include "update/update.h"

static void test_update(void)
{
    te_version a = { 0 };
    te_version b = { 0 };
    CHECK(update_parse_version("0.5.9", &a) && a.major == 0 && a.minor == 5 && a.patch == 9);
    CHECK(update_parse_version("v0.5.10", &b) && update_version_cmp(&b, &a) > 0);   /* 10 > 9, not text order */
    CHECK(update_parse_version("v1.0.0", &b) && update_version_cmp(&b, &a) > 0 && update_version_cmp(&a, &b) < 0);
    CHECK(update_parse_version("0.5.9", &b) && update_version_cmp(&a, &b) == 0);
    static const char *const bad[] = { "", "v", "1.2", "1.2.3.4", "1.2.x", "01.2.3x", "1..3", "-1.2.3", "1.2.3 ",
                                       "65536.0.0", "123456.1.1", "v1.2.3-rc1", "../1.2.3" };
    for (size_t i = 0; i < TE_ARRAY_LEN(bad); i++) {
        CHECK(!update_parse_version(bad[i], &b));
    }
    char s[TE_UPD_VERSION_MAX] = { 0 };
    update_version_str(&a, s, sizeof s);
    CHECK(strcmp(s, "0.5.9") == 0);

    /* The top-level tag_name only. */
    const char *j1 = "{\"name\":\"FeTerm 0.6.0\",\"tag_name\":\"v0.6.0\",\"description\":\"x\"}";
    CHECK(update_tag_from_json(j1, strlen(j1), &b) && b.minor == 6 && b.patch == 0);
    const char *j2 = "{ \"description\" : \"\\\"tag_name\\\":\\\"v9.9.9\\\"\", \"assets\": {\"tag_name\": \"v8.8.8\"},"
                     "\n \"tag_name\" : \"v0.6.1\" }";
    CHECK(update_tag_from_json(j2, strlen(j2), &b) && b.major == 0 && b.patch == 1);
    const char *j3 = "{\"assets\":[{\"tag_name\":\"v9.9.9\"}],\"name\":\"x\"}";
    CHECK(!update_tag_from_json(j3, strlen(j3), &b));                  /* nested only: none */
    const char *j4 = "{\"tag_name\":\"v0.6.0; rm -rf\"}";
    CHECK(!update_tag_from_json(j4, strlen(j4), &b));                  /* not a version */
    const char *j5 = "{\"tag_name\":\"v0.6.\\u0030\"}";
    CHECK(!update_tag_from_json(j5, strlen(j5), &b));                  /* escapes are never decoded into a tag */
    const char *j6 = "[\"tag_name\",\"v1.0.0\"]";
    CHECK(!update_tag_from_json(j6, strlen(j6), &b));
    CHECK(!update_tag_from_json("{\"tag_name\":\"v1.0.0", 18, &b));    /* cut short */
    CHECK(!update_tag_from_json(j1, 0, &b));
    char deep[300] = { 0 };
    for (int i = 0; i < 100; i++) deep[i] = '[';
    deep[0] = '{';
    CHECK(!update_tag_from_json(deep, strlen(deep), &b));              /* nesting limit */

    /* SHA256SUMS lines. */
    const char *sums =
        "4f1d0000000000000000000000000000000000000000000000000000000000aa  feterm-0.6.0-windows-x64.zip\n"
        "00112233445566778899aabbccddeeff00112233445566778899AABBCCDDEEFF *feterm-0.6.0-windows-x64-setup.exe\r\n"
        "zz112233445566778899aabbccddeeff00112233445566778899aabbccddeeff  feterm-0.6.1-windows-x64-setup.exe\n";
    uint8_t h[32] = { 0 };
    CHECK(update_sum_for(sums, strlen(sums), "feterm-0.6.0-windows-x64-setup.exe", h) && h[0] == 0x00 && h[1] == 0x11 &&
          h[31] == 0xFF);
    CHECK(!update_sum_for(sums, strlen(sums), "feterm-0.6.1-windows-x64-setup.exe", h));   /* bad hex */
    CHECK(!update_sum_for(sums, strlen(sums), "feterm-0.6.0-windows-x64-setup", h));       /* exact name only */
    CHECK(!update_sum_for(sums, strlen(sums), "setup.exe", h));

    char name[96] = { 0 };
    char path[256] = { 0 };
    CHECK(update_parse_version("0.6.0", &b) && update_setup_name(&b, name, sizeof name) == TE_OK);
    CHECK(strcmp(name, "feterm-0.6.0-windows-x64-setup.exe") == 0);
    CHECK(update_download_path(&b, name, path, sizeof path) == TE_OK &&
          strcmp(path, "/faheeme/feterm/-/releases/v0.6.0/downloads/feterm-0.6.0-windows-x64-setup.exe") == 0);
    CHECK(update_page_url(&b, path, sizeof path) == TE_OK &&
          strcmp(path, "https://gitlab.com/faheeme/feterm/-/releases/v0.6.0") == 0);

    /* State: round trip, junk ignored, due once a day. */
    char dir[512] = { 0 };
    (void)tmp_template(dir, sizeof dir, "te-upd");
    if (mkdtemp(dir) == nullptr) {
        CHECK(false);
        return;
    }
    char file[600] = { 0 };
    CHECK(str_fmt(file, sizeof file, "%s/update.ini", dir) == TE_OK);
    te_update_state st = { .last_check = 1700000000 };
    (void)str_copy(st.skip, sizeof st.skip, "0.6.0");
    CHECK(update_state_save(file, &st) == TE_OK);
    CHECK(update_state_save(file, &st) == TE_OK);   /* replaces the old file */
    te_update_state r = { 0 };
    update_state_load(file, &r);
    CHECK(r.last_check == 1700000000 && strcmp(r.skip, "0.6.0") == 0);
    FILE *f = fopen(file, "wb");
    if (f != nullptr) {
        fputs("[update]\nlast_check = -5\nskip = ../../x\n", f);
        fclose(f);
    }
    update_state_load(file, &r);
    CHECK(r.last_check == 0 && r.skip[0] == '\0');
    CHECK(update_due(&r, 1700000000));
    r.last_check = 1700000000;
    CHECK(!update_due(&r, 1700000000 + 3600) && update_due(&r, 1700000000 + 24 * 3600));
    CHECK(update_due(&r, 1600000000));   /* clock went back: check again */
    (void)remove(file);
    (void)rmdir(dir);
}
