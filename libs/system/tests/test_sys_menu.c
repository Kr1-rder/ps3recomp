/* cc -std=gnu17 -I include libs/system/tests/test_sys_menu.c -o /tmp/test_sys_menu && /tmp/test_sys_menu
 *
 * The settings menu over the picture (sys_menu.c): value cycling, the scrolled list's first row, the INI text read
 * and changed as ps3_settings reads and changes it, the list's order and headings, the hotkey and the keys while it is
 * open (every key taken, the closing key's auto-repeat too), live settings applied at once and next-start ones only
 * written, the file written when it closes with its other lines kept, and the pad: nothing reaches the title while it
 * is open, nor after it closes until what was held is let go. Then a port's own headings, a row that does something once,
 * and up and down held. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
/* The settings file there but not readable (Windows: the launcher or a scanner holding it): the menu's reads fail when
 * the test says. */
static int s_fail_read;
static FILE* menu_test_fopen(const char* path, const char* mode)
{
    if (s_fail_read && !strcmp(mode, "rb")) { errno = EACCES; return NULL; }
    return fopen(path, mode);
}
#define fopen menu_test_fopen
#include "../sys_menu.c"
#undef fopen

#include <unistd.h>

static char s_path[512];
const char* ps3_settings_path(void) { return s_path; }
const char* ps3_settings_str(const char* section, const char* key, const char* env, const char* def)
{
    (void)env;
    if (!strcmp(section, "graphics") && !strcmp(key, "cas")) return "low";   /* as if the runtime had it */
    return def;
}
int ps3_settings_ieq(const char* a, const char* b)
{
    for (; *a && *b; a++, b++)
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
    return *a == *b;
}

static unsigned failures;
#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr); failures++; } } while (0)

static char s_applied[64];
static int s_applies;
static void apply_vsync(const char* v) { snprintf(s_applied, sizeof s_applied, "%s", v); s_applies++; }
static const char* s_mode_now = "windowed";
static const char* get_mode(void) { return s_mode_now; }
static void apply_mode(const char* v) { s_mode_now = !strcmp(v, "borderless") ? "borderless" : "windowed"; }

static const char* const k_onoff[] = { "off", "on" };
static const char* const k_mode[] = { "windowed", "borderless" };
static const char* const k_mode_n[] = { "Windowed", "Borderless" };
static const char* const k_rs[] = { "1", "1.5", "2" };
static const char* const k_rs_n[] = { "720p", "1080p", "1440p" };
static const char* const k_sharp[] = { "off", "low", "medium", "high", "max" };

static char* slurp(const char* p)
{
    char* t = read_text(p);
    return t ? t : (char*)calloc(1, 1);
}

static void test_pure(void)
{
    CHECK(ps3_menu_cycle(0, 3, 1) == 1);
    CHECK(ps3_menu_cycle(2, 3, 1) == 0);
    CHECK(ps3_menu_cycle(0, 3, -1) == 2);
    CHECK(ps3_menu_cycle(-1, 3, 1) == 0);
    CHECK(ps3_menu_cycle(-1, 3, -1) == 2);
    CHECK(ps3_menu_cycle(0, 0, 1) == -1);

    CHECK(ps3_menu_first_row(5, 4, 10, 0) == 0);    /* all fit */
    CHECK(ps3_menu_first_row(20, 3, 8, 0) == 0);
    CHECK(ps3_menu_first_row(20, 8, 8, 0) == 1);    /* the cursor one past the end: one row down */
    CHECK(ps3_menu_first_row(20, 19, 8, 0) == 12);
    CHECK(ps3_menu_first_row(20, 5, 8, 12) == 4);   /* back up: the row above the cursor shows */
    CHECK(ps3_menu_first_row(20, 10, 8, 5) == 5);   /* in view: it stays */
    CHECK(ps3_menu_first_row(20, 0, 8, 7) == 0);

    char v[64];
    const char* ini = "; my settings\n[display]\nvsync = off ; I like tearing\nmode=\"borderless\"\n\n[graphics]\n"
                      "Scaling = fsr1\r\nbad line\n# cas = high\n";
    CHECK(ps3_menu_ini_get(ini, "display", "vsync", v, sizeof v) && !strcmp(v, "off"));
    CHECK(ps3_menu_ini_get(ini, "DISPLAY", "mode", v, sizeof v) && !strcmp(v, "borderless"));
    CHECK(ps3_menu_ini_get(ini, "graphics", "scaling", v, sizeof v) && !strcmp(v, "fsr1"));
    CHECK(!ps3_menu_ini_get(ini, "graphics", "cas", v, sizeof v));        /* commented out */
    CHECK(!ps3_menu_ini_get(ini, "graphics", "vsync", v, sizeof v));      /* another section's */
    CHECK(!ps3_menu_ini_get(NULL, "graphics", "vsync", v, sizeof v));

    char* t = ps3_menu_ini_put(ini, "display", "vsync", "on");   /* in place, its comment kept */
    CHECK(t && strstr(t, "\nvsync = on ; I like tearing\n") && strstr(t, "; my settings\n[display]\n"));
    free(t);
    t = ps3_menu_ini_put(ini, "graphics", "scaling", "dlss");   /* the file's spelling of the key, its \r\n */
    CHECK(t && strstr(t, "\nScaling = dlss\r\nbad line\n"));
    free(t);
    t = ps3_menu_ini_put(ini, "display", "show_fps", "overlay");   /* after the section's last key */
    CHECK(t && strstr(t, "mode=\"borderless\"\nshow_fps = overlay\n\n[graphics]"));
    free(t);
    t = ps3_menu_ini_put(ini, "system", "menu_key", "F2");   /* a new section at the end */
    CHECK(t && strstr(t, "# cas = high\n\n[system]\nmenu_key = F2\n"));
    free(t);
    t = ps3_menu_ini_put("", "display", "vsync", "off");
    CHECK(t && !strcmp(t, "[display]\nvsync = off\n"));
    free(t);
    t = ps3_menu_ini_put("[a]\nx = 1", "a", "y", "2");   /* no line end at the end */
    CHECK(t && !strcmp(t, "[a]\nx = 1\ny = 2\n"));
    free(t);
    t = ps3_menu_ini_put("[a]\nx = 1\n", "a", "x", "a;b");   /* quoted as ps3_settings quotes it */
    CHECK(t && !strcmp(t, "[a]\nx = \"a;b\"\n"));
    CHECK(t && ps3_menu_ini_get(t, "a", "x", v, sizeof v) && !strcmp(v, "a;b"));
    free(t);
}

/* Reports as cellPad hands them over while the menu is active. */
static int s_escapes;
static void escaped(void) { s_escapes++; }
static void pad(uint32_t b) { if (ps3_menu_active()) ps3_menu_pad(b, 128, 128); }

static void test_menu(void)
{
    /* The host's temp folder: there is no /tmp on Windows. */
    const char* tmp = getenv("TMPDIR");
    if (!tmp || !*tmp) tmp = getenv("TEMP");
    if (!tmp || !*tmp) tmp = getenv("TMP");
    if (!tmp || !*tmp) tmp = "/tmp";
    snprintf(s_path, sizeof s_path, "%s/test_sys_menu_%d.ini", tmp, (int)getpid());
    FILE* f = fopen(s_path, "wb");
    CHECK(f != NULL);
    if (f) {
        fputs("; kept\n[graphics]\nrender_scale = 2 ; mine\n[display]\nvsync = on\n", f);
        fclose(f);
    }

    /* added before the renderer says it draws: nothing opens */
    CHECK(ps3_menu_add("graphics", "render_scale", "Internal resolution", k_rs, k_rs_n, 3, "1", NULL, NULL) == 0);
    CHECK(ps3_menu_add("display", "vsync", "VSync", k_onoff, NULL, 2, "on", apply_vsync, NULL) == 1);
    CHECK(ps3_menu_add("display", "mode", "Window", k_mode, k_mode_n, 2, "windowed", apply_mode, get_mode) == 2);
    CHECK(ps3_menu_add("graphics", "cas", "CAS sharpening", k_sharp, NULL, 5, "off", NULL, NULL) == 3);
    CHECK(ps3_menu_add("display", "vsync", "again", k_onoff, NULL, 2, "on", NULL, NULL) == -1);   /* already in */
    CHECK(ps3_menu_add("display", "x", "bad", k_onoff, NULL, 0, "on", NULL, NULL) == -1);
    CHECK(ps3_menu_key(0x70, 0) == 0);   /* F1: no renderer, no hotkey */
    ps3_menu_drawn();
    CHECK(ps3_menu_key(0x70, 0) == 0);   /* no hotkey yet */
    ps3_menu_set_hotkey(0x70);
    CHECK(!ps3_menu_active() && ps3_menu_state() == 0);
    CHECK(ps3_menu_key(0x41, 0) == 0);   /* A: the game's */

    CHECK(ps3_menu_key(0x70, 0) == 1);
    CHECK(ps3_menu_active() && ps3_menu_state() != 0);
    CHECK(ps3_menu_add("display", "late", "Late", k_onoff, NULL, 2, "on", NULL, NULL) == -1);   /* opened: no more */
    PS3MenuView v;
    CHECK(ps3_menu_view(&v));
    /* live first, under their heading, then the rest */
    CHECK(v.nrows == 6);
    CHECK(v.row[0].heading && !strcmp(v.row[0].label, "Applies now"));
    CHECK(!strcmp(v.row[1].label, "VSync") && !strcmp(v.row[1].value, "on") && v.row[1].live);
    CHECK(!strcmp(v.row[2].label, "Window") && !strcmp(v.row[2].value, "Windowed"));
    CHECK(v.row[3].heading && !strcmp(v.row[3].label, "Applies on next start"));
    CHECK(!strcmp(v.row[4].value, "1440p") && !v.row[4].live);   /* from the file, its comment aside */
    CHECK(!strcmp(v.row[5].value, "low"));                       /* not in the file: the runtime's */
    CHECK(v.cursor == 1 && strstr(v.note, "Changes"));

    /* every key is the menu's while it is open */
    CHECK(ps3_menu_key(0x7A, 0) == 1);   /* F11 */
    CHECK(ps3_menu_key(0x41, 0) == 1);

    /* a live one: applied at once */
    const unsigned st = ps3_menu_state();
    CHECK(ps3_menu_key(0x27, 0) == 1);   /* Right */
    CHECK(s_applies == 1 && !strcmp(s_applied, "off"));
    CHECK(ps3_menu_state() != st);
    CHECK(ps3_menu_view(&v) && !strcmp(v.row[1].value, "off") && v.row[1].changed);
    CHECK(ps3_menu_key(0x27, 1) == 1);   /* held: auto-repeat changes it again */
    CHECK(s_applies == 2 && !strcmp(s_applied, "on"));
    CHECK(ps3_menu_key(0x20, 0) == 1);   /* Space: as Right */
    CHECK(s_applies == 3 && !strcmp(s_applied, "off"));

    /* the cursor moves over the items, past the headings, and wraps */
    CHECK(ps3_menu_key(0x28, 0) == 1);   /* Down: Window */
    CHECK(ps3_menu_key(0x25, 0) == 1);   /* Left: borderless */
    CHECK(!strcmp(s_mode_now, "borderless"));
    CHECK(ps3_menu_key(0x28, 0) == 1);   /* Down: Internal resolution */
    CHECK(ps3_menu_view(&v) && v.cursor == 4 && strstr(v.note, "next start"));
    CHECK(ps3_menu_key(0x25, 0) == 1);   /* Left: 1080p, only to be written */
    CHECK(ps3_menu_view(&v) && !strcmp(v.row[4].value, "1080p") && v.row[4].changed);
    CHECK(ps3_menu_key(0x26, 0) == 1 && ps3_menu_key(0x26, 0) == 1 && ps3_menu_key(0x26, 0) == 1);   /* Up x3 */
    CHECK(ps3_menu_view(&v) && v.cursor == 5);   /* wrapped to the last */

    /* closing writes the file, its other lines kept */
    CHECK(ps3_menu_key(0x1B, 0) == 1);   /* Esc */
    CHECK(ps3_menu_state() == 0 && !ps3_menu_view(&v));
    char* t = slurp(s_path);
    char val[64];
    CHECK(strstr(t, "; kept\n[graphics]\nrender_scale = 1.5 ; mine\n"));
    CHECK(ps3_menu_ini_get(t, "display", "vsync", val, sizeof val) && !strcmp(val, "off"));
    CHECK(ps3_menu_ini_get(t, "display", "mode", val, sizeof val) && !strcmp(val, "borderless"));
    CHECK(!ps3_menu_ini_get(t, "graphics", "cas", val, sizeof val));   /* not changed: not written */
    free(t);
    CHECK(ps3_menu_key(0x1B, 1) == 1);   /* Esc still held: its repeat is not the window's (Esc may quit) */
    CHECK(ps3_menu_key(0x1B, 1) == 1);
    CHECK(ps3_menu_key(0x1B, 0) == 0);   /* a new press is */
    CHECK(ps3_menu_key(0x70, 1) == 1 && ps3_menu_state() == 0);   /* the hotkey held from before: does not open */

    /* the pad: the title gets nothing until all is let go after the close */
    CHECK(ps3_menu_active());   /* holding */
    pad(BTN_CROSS);
    CHECK(ps3_menu_active());
    pad(0);
    CHECK(!ps3_menu_active());

    /* the pad works the open menu: held as it opened is no press; the D-pad and the stick move and change */
    s_mode_now = "windowed";   /* F11 meanwhile: the menu shows what is in use */
    CHECK(ps3_menu_key(0x70, 0) == 1);
    CHECK(ps3_menu_view(&v) && !strcmp(v.row[2].value, "Windowed") && v.cursor == 5);
    pad(BTN_CROSS);              /* held from before */
    CHECK(ps3_menu_state() != 0);
    pad(0);
    pad(BTN_UP);                 /* cursor: Internal resolution */
    pad(0);
    ps3_menu_pad(0, 0, 128);     /* the stick left: 720p */
    ps3_menu_pad(0, 0, 128);     /* held: once */
    ps3_menu_pad(0, 128, 128);
    CHECK(ps3_menu_view(&v) && v.cursor == 4 && !strcmp(v.row[4].value, "720p"));
    ps3_menu_pad(0, 128, 0);     /* the stick up: Window */
    ps3_menu_pad(0, 128, 128);
    pad(BTN_RIGHT);              /* borderless, applied */
    CHECK(!strcmp(s_mode_now, "borderless"));
    pad(0);
    pad(BTN_CIRCLE);             /* closes */
    CHECK(ps3_menu_state() == 0 && ps3_menu_active());
    t = slurp(s_path);
    CHECK(ps3_menu_ini_get(t, "graphics", "render_scale", val, sizeof val) && !strcmp(val, "1"));
    free(t);
    /* held past the limit: the title gets it back anyway */
    s_hold_since = now_ms() - HOLD_MAX_MS - 1;
    pad(BTN_CIRCLE);
    CHECK(!ps3_menu_active());

    /* up or down held on the pad goes on, by the D-pad or the stick, and stops at the end; let go, it stops */
    CHECK(ps3_menu_key(0x70, 0) == 1);
    const int cursor = s_cursor;
    ps3_menu_pad(BTN_DOWN, 128, 128);   /* held as it opened */
    s_again = 0;
    ps3_menu_pad(BTN_DOWN, 128, 128);
    CHECK(s_cursor == cursor);
    for (int stick = 0; stick < 2; stick++) {
        const uint32_t down = stick ? 0 : BTN_DOWN;
        const int ly = stick ? 255 : 128;
        s_cursor = 0;
        ps3_menu_pad(0, 128, 128);
        ps3_menu_pad(down, 128, ly);
        CHECK(s_cursor == 1);
        ps3_menu_pad(down, 128, ly);    /* not yet */
        CHECK(s_cursor == 1 && s_again > now_ms());
        s_again = 0;
        ps3_menu_pad(down, 128, ly);
        CHECK(s_cursor == 2 && s_again > now_ms());
        for (int i = 0; i < s_n + 3; i++) { s_again = 0; ps3_menu_pad(down, 128, ly); }
        CHECK(s_cursor == s_n - 1);
        ps3_menu_pad(0, 128, 128);
        s_again = 0;
        ps3_menu_pad(0, 128, 128);
        CHECK(s_cursor == s_n - 1);
        ps3_menu_pad(down, 128, ly);    /* a new press goes round */
        CHECK(s_cursor == 0);
        ps3_menu_pad(0, 128, 128);
    }
    CHECK(ps3_menu_key(0x26, 1) == 1 && s_cursor == 0);    /* the keyboard's repeat stops too */
    CHECK(ps3_menu_key(0x26, 0) == 1 && s_cursor == s_n - 1);
    ps3_menu_pad(0, 0, 128);            /* left held: once, as before */
    const int was = s_rev;
    s_again = 0;
    ps3_menu_pad(0, 0, 128);
    CHECK((int)s_rev == was);
    ps3_menu_pad(0, 128, 128);
    CHECK(ps3_menu_key(0x27, 0) == 1);  /* and back */
    s_cursor = cursor;

    /* Esc as the port's own: a new press while the menu is closed, never the one that closed it */
    ps3_menu_set_escape(escaped);
    CHECK(ps3_menu_key(0x1B, 0) == 1 && ps3_menu_state() == 0 && s_escapes == 0);
    CHECK(ps3_menu_key(0x1B, 1) == 1 && s_escapes == 0);
    CHECK(ps3_menu_key(0x1B, 0) == 1 && s_escapes == 1);
    ps3_menu_set_escape(NULL);
    CHECK(ps3_menu_key(0x1B, 0) == 0 && s_escapes == 1);

    /* the hotkey closes it too; nothing changed, the file is left as it is */
    t = slurp(s_path);
    CHECK(ps3_menu_key(0x70, 0) == 1 && ps3_menu_key(0x70, 0) == 1 && ps3_menu_state() == 0);
    char* t2 = slurp(s_path);
    CHECK(!strcmp(t, t2));
    free(t);
    free(t2);

    /* a file that cannot be written: the change stays, for the next close */
    char keep[512];
    snprintf(keep, sizeof keep, "%s", s_path);
    snprintf(s_path, sizeof s_path, "/nonexistent-dir/x.ini");
    pad(0);
    CHECK(ps3_menu_key(0x70, 0) == 1 && ps3_menu_key(0x27, 0) == 1);   /* Window: windowed */
    CHECK(ps3_menu_key(0x0D, 0) == 1);   /* Enter closes */
    CHECK(s_it[2].dirty);
    snprintf(s_path, sizeof s_path, "%s", keep);
    pad(0);
    CHECK(ps3_menu_key(0x70, 0) == 1 && ps3_menu_key(0x08, 0) == 1);   /* Backspace closes: written now */
    CHECK(!s_it[2].dirty);
    t = slurp(s_path);
    CHECK(ps3_menu_ini_get(t, "display", "mode", val, sizeof val) && !strcmp(val, "windowed"));
    free(t);

    /* the file there but not readable as it closes: left as it is (not rewritten from nothing with only the menu's
     * keys), the change kept for the next close */
    char* before = slurp(s_path);
    pad(0);
    CHECK(ps3_menu_key(0x70, 0) == 1 && ps3_menu_key(0x27, 0) == 1);   /* Window: borderless */
    s_fail_read = 1;
    CHECK(ps3_menu_key(0x0D, 0) == 1);
    s_fail_read = 0;
    CHECK(s_it[2].dirty);
    t = slurp(s_path);
    CHECK(!strcmp(t, before) && strstr(t, "; kept\n[graphics]\n"));
    free(t);
    free(before);
    pad(0);
    CHECK(ps3_menu_key(0x70, 0) == 1 && ps3_menu_key(0x1B, 0) == 1);   /* readable again: written, the rest kept */
    CHECK(!s_it[2].dirty);
    t = slurp(s_path);
    CHECK(ps3_menu_ini_get(t, "display", "mode", val, sizeof val) && !strcmp(val, "borderless"));
    CHECK(strstr(t, "; kept\n[graphics]\n") != NULL);
    free(t);

    /* a setting changed by a key of its own: applied, written, the rest of the file kept; an unknown one refused */
    CHECK(ps3_menu_set("display", "mode", "windowed") == 1);
    t = slurp(s_path);
    CHECK(ps3_menu_ini_get(t, "display", "mode", val, sizeof val) && !strcmp(val, "windowed"));
    CHECK(strstr(t, "; kept\n[graphics]\n") != NULL && !s_it[2].dirty);
    free(t);
    CHECK(!ps3_menu_set("display", "mode", "sideways") && !ps3_menu_set("display", "none", "on"));

    /* the hold after a close ends by itself once HOLD_MAX_MS is past, even with no report from port 0 */
    CHECK(ps3_menu_active() && ps3_menu_state() == 0);
    s_hold_since = now_ms() - HOLD_MAX_MS - 1;
    CHECK(!ps3_menu_active());
    remove(s_path);
}

static int s_left;
static void apply_leave(const char* v) { if (!strcmp(v, "leave")) s_left++; }
static const char* get_leave(void) { return "stay"; }

/* The port's own headings, a row that does something once, and up and down held on a controller. */
static void test_groups(void)
{
    static const char* const k_leave[] = { "stay", "sure", "leave" };
    static const char* const picture[] = { "graphics.cas", "display.mode", "display.none", NULL };
    static const char* const game[] = { "menu.leave", NULL };
    static const PS3MenuGroup groups[] = { { "Picture", picture }, { "This game", game } };
    s_n = s_loaded = s_cursor = 0;
    s_path[0] = 0;
    CHECK(ps3_menu_add("graphics", "render_scale", "Internal resolution", k_rs, k_rs_n, 3, "1", NULL, NULL) == 0);
    CHECK(ps3_menu_add("display", "mode", "Window", k_mode, k_mode_n, 2, "windowed", apply_mode, get_mode) == 1);
    CHECK(ps3_menu_add("graphics", "cas", "CAS sharpening", k_sharp, NULL, 5, "off", NULL, NULL) == 2);
    CHECK(ps3_menu_add("menu", "leave", "Leave", k_leave, NULL, 3, "stay", apply_leave, get_leave) == 3);
    ps3_menu_action(3);
    ps3_menu_groups(groups, 2);
    PS3MenuView v;
    CHECK(ps3_menu_key(0x70, 0) == 1 && ps3_menu_view(&v));
    CHECK(v.nrows == 7);
    CHECK(v.row[0].heading && !strcmp(v.row[0].label, "Picture"));
    CHECK(!strcmp(v.row[1].label, "CAS sharpening") && !v.row[1].live);
    CHECK(!strcmp(v.row[2].label, "Window") && v.row[2].live);
    CHECK(v.row[3].heading && !strcmp(v.row[3].label, "This game") && !strcmp(v.row[4].label, "Leave"));
    CHECK(v.row[5].heading && !strcmp(v.row[5].label, "Other") && !strcmp(v.row[6].label, "Internal resolution"));

    /* down held: one step, then on by itself after a while, and it stops when let go */
    CHECK(v.cursor == 1);
    pad(0);
    pad(BTN_DOWN);
    pad(BTN_DOWN);
    CHECK(ps3_menu_view(&v) && v.cursor == 2);
    s_again = now_ms();
    pad(BTN_DOWN);
    pad(BTN_DOWN);
    CHECK(ps3_menu_view(&v) && v.cursor == 4);
    pad(0);
    s_again = 0;
    pad(0);
    CHECK(ps3_menu_view(&v) && v.cursor == 4);

    /* the action: a held key does not go through it, moving away takes it back, and Enter moves it on */
    CHECK(ps3_menu_key(0x27, 0) == 1 && ps3_menu_key(0x27, 1) == 1 && ps3_menu_key(0x27, 1) == 1 && !s_left);
    CHECK(ps3_menu_view(&v) && !strcmp(v.row[4].value, "sure"));
    CHECK(ps3_menu_key(0x26, 0) == 1 && ps3_menu_key(0x28, 0) == 1);
    CHECK(ps3_menu_view(&v) && v.cursor == 4 && !strcmp(v.row[4].value, "stay"));
    CHECK(ps3_menu_key(0x0D, 0) == 1 && ps3_menu_key(0x0D, 1) == 1 && !s_left && ps3_menu_state());
    pad(BTN_CROSS);
    CHECK(s_left == 1 && !s_it[3].dirty);
    pad(0);
    pad(BTN_CIRCLE);
    CHECK(!ps3_menu_state());

    /* the stick held goes on too, and a menu opened with it held waits for it to be let go */
    pad(0);
    CHECK(ps3_menu_key(0x70, 0) == 1 && ps3_menu_view(&v) && v.cursor == 4);
    ps3_menu_pad(0, 128, 0);
    s_again = 0;
    ps3_menu_pad(0, 128, 0);
    CHECK(ps3_menu_view(&v) && v.cursor == 4);
    ps3_menu_pad(0, 128, 128);
    ps3_menu_pad(0, 128, 0);
    s_again = 0;
    ps3_menu_pad(0, 128, 0);
    CHECK(ps3_menu_view(&v) && v.cursor == 1);
    ps3_menu_close();
}

int main(void)
{
    test_pure();
    test_menu();
    test_groups();
    if (failures) {
        fprintf(stderr, "test_sys_menu: %u failure(s)\n", failures);
        return 1;
    }
    printf("test_sys_menu: ok\n");
    return 0;
}
