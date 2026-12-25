/*
 * ps3recomp - a port's settings menu over the title's picture (see sys_menu.h)
 */
#include "sys_menu.h"
#include "ps3emu/ps3_settings.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
static unsigned long long now_ms(void) { return GetTickCount64(); }
static void sleep_ms(unsigned ms) { Sleep(ms); }
static int replace_file(const char* from, const char* to)
{
    return MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) ? 0 : -1;
}
#else
#include <time.h>
static unsigned long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long long)ts.tv_sec * 1000ull + (unsigned long long)ts.tv_nsec / 1000000ull;
}
static void sleep_ms(unsigned ms)
{
    struct timespec ts = { (time_t)(ms / 1000u), (long)(ms % 1000u) * 1000000L };
    nanosleep(&ts, NULL);
}
static int replace_file(const char* from, const char* to) { return rename(from, to); }
#endif

/* The pad's buttons as cellPad packs them: (DIGITAL2 << 8) | DIGITAL1. */
#define BTN_UP     0x0010u
#define BTN_RIGHT  0x0020u
#define BTN_DOWN   0x0040u
#define BTN_LEFT   0x0080u
#define BTN_START  0x0008u
#define BTN_CIRCLE 0x2000u
#define BTN_CROSS  0x4000u

/* Windows' virtual-key codes the menu reads. */
#define VK_BACK_   0x08
#define VK_RETURN_ 0x0D
#define VK_ESCAPE_ 0x1B
#define VK_SPACE_  0x20
#define VK_LEFT_   0x25
#define VK_UP_     0x26
#define VK_RIGHT_  0x27
#define VK_DOWN_   0x28

#define REPEAT_AFTER_MS 350   /* up or down held on the pad goes on after this, */
#define REPEAT_EACH_MS  90    /* a row each */
#define HOLD_MAX_MS 1500   /* what was held as the menu closed goes back to the title by then, let go or not */

typedef struct {
    const char* section;
    const char* key;
    const char* label;
    const char* const* values;
    const char* const* names;
    int n;
    const char* def;
    PS3MenuApply apply;
    PS3MenuGet get;
    int cur;                 /* the value index, -1: raw, a value the list does not have */
    char raw[64];
    int first;               /* the index it had when the menu first read it */
    char first_raw[64];
    int dirty;               /* changed since the file was last written */
    int action;              /* ps3_menu_action */
} Item;

static volatile char s_lock;
static void lock(void)   { while (__atomic_test_and_set(&s_lock, __ATOMIC_ACQUIRE)) sleep_ms(0); }
static void unlock(void) { __atomic_clear(&s_lock, __ATOMIC_RELEASE); }

static Item s_it[PS3_MENU_MAX_ITEMS];
static int s_n;
static int s_open;               /* the menu is up */
static int s_hold;               /* closed, but what was held may still be down: the title gets nothing yet */
static unsigned long long s_hold_since;
static unsigned s_rev;           /* bumped at each change of what is drawn */
static int s_cursor;             /* a position in the order (order()) */
static int s_loaded;             /* the values have been read */
static int s_drawn;
static int s_hotkey;
static int s_swallow_vk;         /* the key that closed the menu: its auto-repeat is still the menu's */
static uint32_t s_prev;          /* the last report's buttons; all ones before the first */
static int s_prev_dx, s_prev_dy; /* the stick's side in the last report: -1, 0, 1 */
static int s_way;                /* what the pad holds: -1 up, 1 down, 0 neither, or held as the menu opened */
static unsigned long long s_again;   /* when it moves the next row */
static void (*s_escape)(void);
static const PS3MenuGroup* s_group;
static int s_ngroup;

void ps3_menu_drawn(void) { s_drawn = 1; }
void ps3_menu_set_escape(void (*escape)(void)) { s_escape = escape; }
void ps3_menu_set_hotkey(int vk) { s_hotkey = vk > 0 && vk < 256 ? vk : 0; }

int ps3_menu_active(void)
{
    if (__atomic_load_n(&s_open, __ATOMIC_ACQUIRE)) return 1;
    if (!__atomic_load_n(&s_hold, __ATOMIC_ACQUIRE)) return 0;
    /* holding: never past HOLD_MAX_MS, even when port 0's reports stop reaching ps3_menu_pad (a title reading only
     * another port, a question up the whole time) */
    lock();
    if (s_hold && !s_open && now_ms() - s_hold_since >= HOLD_MAX_MS) __atomic_store_n(&s_hold, 0, __ATOMIC_RELEASE);
    const int held = s_hold;
    unlock();
    return held;
}

unsigned ps3_menu_state(void)
{
    if (!__atomic_load_n(&s_open, __ATOMIC_ACQUIRE)) return 0;
    lock();
    const unsigned st = s_open ? (s_rev << 1) | 1u : 0u;
    unlock();
    return st;
}

/* --- the parts with no state --------------------------------------------------------------------------------------- */

int ps3_menu_cycle(int cur, int n, int dir)
{
    if (n <= 0) return -1;
    if (cur < 0 || cur >= n) return dir < 0 ? n - 1 : 0;
    return ((cur + (dir < 0 ? -1 : 1)) % n + n) % n;
}

int ps3_menu_first_row(int nrows, int cursor, int visible, int prev_first)
{
    if (visible <= 0 || nrows <= visible) return 0;
    int first = prev_first;
    const int top = cursor > 0 ? cursor - 1 : 0;
    if (top < first) first = top;
    if (cursor >= first + visible) first = cursor - visible + 1;
    if (first > nrows - visible) first = nrows - visible;
    if (first < 0) first = 0;
    return first;
}

static int ieq_n(const char* a, size_t n, const char* b)
{
    if (strlen(b) != n) return 0;
    for (size_t i = 0; i < n; i++)
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) return 0;
    return 1;
}

static void trim(const char** b, const char** e)
{
    while (*b < *e && isspace((unsigned char)**b)) (*b)++;
    while (*e > *b && isspace((unsigned char)(*e)[-1])) (*e)--;
}

/* One line [b, e) of an INI text, read the way ps3_settings reads it: 1 a section header (its name in *nb, *ne), 2 a
 * key line (the key in *kb, *ke, the value in *vb, *ve), 0 anything else. */
static int ini_line(const char* b, const char* e, const char** nb, const char** ne, const char** kb, const char** ke,
                    const char** vb, const char** ve)
{
    trim(&b, &e);
    if (b == e || *b == ';' || *b == '#') return 0;
    if (*b == '[') {
        const char* c = memchr(b, ']', (size_t)(e - b));
        if (!c) return 0;
        *nb = b + 1;
        *ne = c;
        trim(nb, ne);
        return 1;
    }
    const char* eq = memchr(b, '=', (size_t)(e - b));
    if (!eq) return 0;
    *kb = b;
    *ke = eq;
    trim(kb, ke);
    const char* v = eq + 1;
    const char* w = e;
    trim(&v, &w);
    if (v < w && *v == '"') {
        const char* q = memchr(v + 1, '"', (size_t)(w - v - 1));
        if (q) { *vb = v + 1; *ve = q; return *kb < *ke ? 2 : 0; }
    }
    for (const char* p = v; p < w; p++)   /* a comment: ';' or '#' after a space, or as the whole value */
        if ((*p == ';' || *p == '#') && (p == v || isspace((unsigned char)p[-1]))) { w = p; break; }
    trim(&v, &w);
    *vb = v;
    *ve = w;
    return *kb < *ke ? 2 : 0;
}

/* Where section.key is in text: its line's [*lb, *le) and value's [*vb, *ve), 1; else 0, and *after the end of the
 * section's last key line (or its header's line), NULL when the text has no such section. */
static int ini_find(const char* text, const char* section, const char* key, const char** lb, const char** le,
                    const char** vb, const char** ve, const char** after)
{
    int in = 0;
    *after = NULL;
    for (const char* b = text; *b;) {
        const char* e = strchr(b, '\n');
        const char* next = e ? e + 1 : b + strlen(b);
        if (!e) e = next;
        const char* le_ = e > b && e[-1] == '\r' ? e - 1 : e;
        const char *nb = NULL, *ne = NULL, *kb = NULL, *ke = NULL, *v0 = NULL, *v1 = NULL;
        const int kind = ini_line(b, le_, &nb, &ne, &kb, &ke, &v0, &v1);
        if (kind == 1) {
            in = ieq_n(nb, (size_t)(ne - nb), section);
            if (in) *after = next;
        } else if (kind == 2 && in) {
            *after = next;
            if (ieq_n(kb, (size_t)(ke - kb), key)) {
                *lb = b; *le = le_; *vb = v0; *ve = v1;
                return 1;
            }
        }
        b = next;
    }
    return 0;
}

int ps3_menu_ini_get(const char* text, const char* section, const char* key, char* out, size_t n)
{
    const char *lb, *le, *vb, *ve, *after;
    if (!text || !ini_find(text, section, key, &lb, &le, &vb, &ve, &after)) return 0;
    if (out && n) snprintf(out, n, "%.*s", (int)(ve - vb), vb);
    return 1;
}

static int needs_quotes(const char* v)
{
    if (!*v) return 0;
    if (isspace((unsigned char)v[0]) || isspace((unsigned char)v[strlen(v) - 1])) return 1;
    return strpbrk(v, ";#\"") != NULL;
}

char* ps3_menu_ini_put(const char* text, const char* section, const char* key, const char* value)
{
    if (!text) text = "";
    if (!value) value = "";
    const char* q = needs_quotes(value) ? "\"" : "";
    const size_t tn = strlen(text);
    const char *lb, *le, *vb, *ve, *after;
    char* out;
    if (ini_find(text, section, key, &lb, &le, &vb, &ve, &after)) {
        /* the key as the file spells it, and a comment after the value */
        const char *kb = lb, *ke = memchr(lb, '=', (size_t)(le - lb));
        trim(&kb, &ke);
        const char* tail = ve;
        if (*tail == '"') tail++;
        while (tail < le && isspace((unsigned char)*tail)) tail++;
        const size_t need = tn + (size_t)(ke - kb) + strlen(value) + (size_t)(le - tail) + 16;
        out = (char*)malloc(need);
        if (!out) return NULL;
        int k = snprintf(out, need, "%.*s%.*s = %s%s%s%s%.*s", (int)(lb - text), text, (int)(ke - kb), kb, q, value,
                         q, tail < le ? " " : "", (int)(le - tail), tail);
        snprintf(out + k, need - (size_t)k, "%s", le);
        return out;
    }
    const size_t need = tn + strlen(section) + strlen(key) + strlen(value) + 16;
    out = (char*)malloc(need);
    if (!out) return NULL;
    if (after) {
        const int at = (int)(after - text);
        const int nl = at > 0 && text[at - 1] != '\n';   /* the section's last line had no line end */
        snprintf(out, need, "%.*s%s%s = %s%s%s\n%s", at, text, nl ? "\n" : "", key, q, value, q, after);
        return out;
    }
    const int nl = tn && text[tn - 1] != '\n';
    const int blank = tn && !(tn >= 2 && text[tn - 1] == '\n' && text[tn - 2] == '\n');
    snprintf(out, need, "%s%s%s[%s]\n%s = %s%s%s\n", text, nl ? "\n" : "", blank ? "\n" : "", section, key, q, value, q);
    return out;
}

/* --- the settings file ---------------------------------------------------------------------------------------------- */

static char* read_text(const char* path)
{
    FILE* f = fopen(path, "rb");
    if (!f) return NULL;
    size_t cap = 4096, n = 0;
    char* s = (char*)malloc(cap);
    while (s) {
        if (n + 1024 + 1 > cap) {
            char* t = (char*)realloc(s, cap * 2);
            if (!t) { free(s); s = NULL; break; }
            s = t;
            cap *= 2;
        }
        const size_t got = fread(s + n, 1, 1024, f);
        n += got;
        if (got < 1024) break;
    }
    if (s && ferror(f)) { free(s); s = NULL; errno = EIO; }   /* half a file is not the file */
    fclose(f);
    if (s) s[n] = 0;
    return s;
}

static int write_text(const char* path, const char* text)
{
    char tmp[1100];
    if (snprintf(tmp, sizeof tmp, "%s.menu.tmp", path) >= (int)sizeof tmp) return -1;
    FILE* f = fopen(tmp, "wb");
    if (!f) return -1;
    const size_t n = strlen(text);
    const int bad = fwrite(text, 1, n, f) != n;
    if (fclose(f) || bad) { remove(tmp); return -1; }
    /* Windows: a virus scanner opening the new file, or anything reading the old one, makes the replace fail for a
     * moment; a few tries before leaving the change for the next close */
    for (int i = 0; replace_file(tmp, path); i++) {
        if (i == 4) { remove(tmp); return -1; }
        sleep_ms(25);
    }
    return 0;
}

static const char* item_value(const Item* it) { return it->cur >= 0 ? it->values[it->cur] : it->raw; }

static void item_set(Item* it, const char* v)
{
    it->cur = -1;
    for (int i = 0; i < it->n; i++)
        if (ps3_settings_ieq(v, it->values[i])) { it->cur = i; break; }
    snprintf(it->raw, sizeof it->raw, "%s", it->cur >= 0 ? "" : v);
}

/* One save at a time: a close on the window's thread and a close on a pad reader's (after a reopen) would otherwise
 * write the same temporary file together. Taken before s_lock, never under it. */
static volatile char s_save_lock;

static void save_changes_locked(void);
static void save_changes(void)
{
    while (__atomic_test_and_set(&s_save_lock, __ATOMIC_ACQUIRE)) sleep_ms(1);
    save_changes_locked();
    __atomic_clear(&s_save_lock, __ATOMIC_RELEASE);
}

/* The changed settings into the file; what could not be written stays changed, for the next close. */
static void save_changes_locked(void)
{
    const char* path = ps3_settings_path();
    char sec[PS3_MENU_MAX_ITEMS][48], key[PS3_MENU_MAX_ITEMS][48], val[PS3_MENU_MAX_ITEMS][64];
    int idx[PS3_MENU_MAX_ITEMS], n = 0;
    lock();
    for (int i = 0; i < s_n; i++)
        if (s_it[i].dirty) {
            snprintf(sec[n], sizeof sec[n], "%s", s_it[i].section);
            snprintf(key[n], sizeof key[n], "%s", s_it[i].key);
            snprintf(val[n], sizeof val[n], "%s", item_value(&s_it[i]));
            idx[n++] = i;
        }
    unlock();
    if (!n) return;
    if (!path || !*path) {
        printf("[menu] no settings file: %d change(s) last only until the game closes\n", n);
        return;
    }
    errno = 0;
    char* text = read_text(path);
    if (!text && errno != ENOENT) {   /* there but not readable now (locked, a read error): never rewritten from nothing */
        printf("[menu] could not read %s: %d change(s) not saved yet\n", path, n);
        return;
    }
    if (!text) text = (char*)calloc(1, 1);   /* none yet: a new one */
    for (int i = 0; i < n && text; i++) {
        char* t = ps3_menu_ini_put(text, sec[i], key[i], val[i]);
        free(text);
        text = t;
    }
    if (!text || write_text(path, text)) {
        printf("[menu] could not write %s: %d change(s) not saved yet\n", path, n);
        free(text);
        return;
    }
    free(text);
    lock();
    for (int i = 0; i < n; i++)
        if (!strcmp(item_value(&s_it[idx[i]]), val[i])) s_it[idx[i]].dirty = 0;   /* unless changed again since */
    unlock();
    for (int i = 0; i < n; i++) printf("[menu] %s.%s = %s (saved)\n", sec[i], key[i], val[i]);
}

/* Each setting's value as the menu opens: a live one's in use now; the first time, the rest's from the file (what the
 * next start will use), else from the runtime's settings, else its default. */
static void load_values(void)
{
    char* text = NULL;
    if (!s_loaded) {
        const char* path = ps3_settings_path();
        if (path && *path) text = read_text(path);
    }
    for (int i = 0; i < s_n; i++) {
        Item* it = &s_it[i];
        const char* v = NULL;
        char fv[64];
        if (it->get) v = it->get();
        if (!s_loaded) {
            if (!v && !it->apply && ps3_menu_ini_get(text, it->section, it->key, fv, sizeof fv)) v = fv;
            if (!v) v = ps3_settings_str(it->section, it->key, NULL, it->def);
            if (!v) v = "";
            lock();
            item_set(it, v);
            it->first = it->cur;
            memcpy(it->first_raw, it->raw, sizeof it->first_raw);
            unlock();
        } else if (v) {
            lock();
            item_set(it, v);
            unlock();
        }
    }
    free(text);
    s_loaded = 1;
}

/* --- the list ------------------------------------------------------------------------------------------------------- */

int ps3_menu_add(const char* section, const char* key, const char* label, const char* const* values,
                 const char* const* names, int n, const char* def, PS3MenuApply apply, PS3MenuGet get)
{
    if (!section || !key || !label || !values || n < 1 || n > PS3_MENU_MAX_VALUES) return -1;
    for (int i = 0; i < n; i++) if (!values[i]) return -1;
    lock();
    int at = -1;
    if (s_n < PS3_MENU_MAX_ITEMS && !s_loaded) {
        at = s_n;
        for (int i = 0; i < s_n; i++)
            if (ps3_settings_ieq(s_it[i].section, section) && ps3_settings_ieq(s_it[i].key, key)) at = -1;
    }
    if (at >= 0) {
        Item* it = &s_it[at];
        memset(it, 0, sizeof *it);
        it->section = section; it->key = key; it->label = label;
        it->values = values; it->names = names; it->n = n;
        it->def = def ? def : values[0];
        it->apply = apply; it->get = apply ? get : NULL;
        it->cur = it->first = 0;
        s_n++;
    }
    unlock();
    return at;
}

void ps3_menu_action(int item)
{
    lock();
    if (item >= 0 && item < s_n) s_it[item].action = 1;
    unlock();
}

void ps3_menu_groups(const PS3MenuGroup* groups, int n)
{
    lock();
    s_group = n > 0 ? groups : NULL;
    s_ngroup = !s_group ? 0 : n < PS3_MENU_MAX_GROUPS ? n : PS3_MENU_MAX_GROUPS;
    unlock();
}

/* it is the setting that "section.key" names. */
static int named(const Item* it, const char* name)
{
    const char* dot = strchr(name, '.');
    return dot && ieq_n(name, (size_t)(dot - name), it->section) && ps3_settings_ieq(dot + 1, it->key);
}

/* The items in the order shown, and each one's heading in grp: by the port's groups, else the live ones (0), then the
 * rest (1), each as added. Under the lock. */
static int order(int* out, int* grp)
{
    int k = 0;
    if (s_group) {
        char placed[PS3_MENU_MAX_ITEMS] = { 0 };
        for (int g = 0; g < s_ngroup; g++)
            for (const char* const* w = s_group[g].items; *w; w++)
                for (int i = 0; i < s_n; i++)
                    if (!placed[i] && named(&s_it[i], *w)) { placed[i] = 1; grp[k] = g; out[k++] = i; }
        for (int i = 0; i < s_n; i++)
            if (!placed[i]) { grp[k] = s_ngroup; out[k++] = i; }
        return k;
    }
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < s_n; i++)
            if ((s_it[i].apply != NULL) == (pass == 0)) { grp[k] = pass; out[k++] = i; }
    return k;
}

int ps3_menu_view(PS3MenuView* v)
{
    memset(v, 0, sizeof *v);
    lock();
    if (!s_open) { unlock(); return 0; }
    int ord[PS3_MENU_MAX_ITEMS], grp[PS3_MENU_MAX_ITEMS];
    const int k = order(ord, grp);
    snprintf(v->title, sizeof v->title, "Settings");
    v->cursor = -1;
    int last = -1;
    for (int j = 0; j < k && v->nrows < PS3_MENU_ROWS; j++) {
        const Item* it = &s_it[ord[j]];
        const int live = it->apply != NULL;
        if (grp[j] != last) {   /* a heading before each kind, or group */
            PS3MenuRow* h = &v->row[v->nrows++];
            snprintf(h->label, sizeof h->label, "%s", !s_group ? (live ? "Applies now" : "Applies on next start")
                                                      : grp[j] < s_ngroup ? s_group[grp[j]].name : "Other");
            h->heading = 1;
            h->live = live;
            last = grp[j];
            if (v->nrows >= PS3_MENU_ROWS) break;
        }
        PS3MenuRow* r = &v->row[v->nrows];
        snprintf(r->label, sizeof r->label, "%s", it->label);
        if (it->cur >= 0) snprintf(r->value, sizeof r->value, "%s", it->names ? it->names[it->cur] : it->values[it->cur]);
        else snprintf(r->value, sizeof r->value, "%s", it->raw[0] ? it->raw : "(not set)");
        r->live = live;
        r->changed = it->cur != it->first || (it->cur < 0 && strcmp(it->raw, it->first_raw));
        if (j == s_cursor) {
            v->cursor = v->nrows;
            snprintf(v->note, sizeof v->note, "%s", it->action ? "Asks once more before it does it."
                                                         : live ? "Changes as you choose it."
                                                         : "Saved now; the game uses it from its next start.");
        }
        v->nrows++;
    }
    snprintf(v->hint, sizeof v->hint, "%s",
             s_group ? "Up, Down: choose     Left, Right: change     Enter or Esc: close"
                     : "Up/Down choose    Left/Right change    Enter or Esc close");
    unlock();
    return 1;
}

static void menu_open(void)
{
    load_values();
    lock();
    if (s_cursor >= s_n) s_cursor = 0;
    s_prev = 0xFFFFFFFFu;
    s_prev_dx = s_prev_dy = 0;
    s_way = 0;
    s_hold = 0;
    s_rev++;
    __atomic_store_n(&s_open, 1, __ATOMIC_RELEASE);
    unlock();
    printf("[menu] open\n");
}

void ps3_menu_close(void)
{
    lock();
    const int was = s_open;
    if (was) {
        s_hold_since = now_ms();
        __atomic_store_n(&s_hold, 1, __ATOMIC_RELEASE);
        __atomic_store_n(&s_open, 0, __ATOMIC_RELEASE);
        s_rev++;
    }
    unlock();
    if (!was) return;
    printf("[menu] closed\n");
    save_changes();
}

/* The item under the cursor is an action. */
static int on_action(void)
{
    lock();
    int ord[PS3_MENU_MAX_ITEMS], grp[PS3_MENU_MAX_ITEMS];
    const int k = order(ord, grp);
    const int yes = s_cursor >= 0 && s_cursor < k && s_it[ord[s_cursor]].action;
    unlock();
    return yes;
}

static void menu_move(int dir, int held)
{
    lock();
    if (s_n > 0 && !(held && (s_cursor + dir < 0 || s_cursor + dir >= s_n))) {   /* held, it stops at the ends */
        for (int i = 0; i < s_n; i++)
            if (s_it[i].action) s_it[i].cur = 0;   /* one half asked for is not any more */
        s_cursor = (s_cursor + dir + s_n) % s_n;
        s_rev++;
    }
    unlock();
}

static void menu_change(int dir)
{
    PS3MenuApply apply = NULL;
    const char* value = NULL;
    lock();
    int ord[PS3_MENU_MAX_ITEMS], grp[PS3_MENU_MAX_ITEMS];
    const int k = order(ord, grp);
    if (s_cursor >= 0 && s_cursor < k) {
        Item* it = &s_it[ord[s_cursor]];
        it->cur = ps3_menu_cycle(it->cur, it->n, dir);
        it->dirty = !it->action;
        s_rev++;
        apply = it->apply;
        value = it->values[it->cur];
    }
    unlock();
    if (apply && value) apply(value);
}

int ps3_menu_set(const char* section, const char* key, const char* value)
{
    PS3MenuApply apply = NULL;
    const char* v = NULL;
    lock();
    for (int i = 0; i < s_n && !v; i++) {
        Item* it = &s_it[i];
        if (!ps3_settings_ieq(it->section, section) || !ps3_settings_ieq(it->key, key)) continue;
        for (int j = 0; j < it->n && !v; j++) {
            if (!ps3_settings_ieq(it->values[j], value)) continue;
            it->cur = j;
            it->dirty = 1;
            apply = it->apply;
            v = it->values[j];
            s_rev++;
        }
    }
    unlock();
    if (!v) return 0;
    if (apply) apply(v);
    save_changes();
    return 1;
}

int ps3_menu_key(int vk, int repeat)
{
    if (vk == VK_ESCAPE_ && s_escape && !__atomic_load_n(&s_open, __ATOMIC_ACQUIRE)) {
        if (!repeat) s_escape();
        return 1;
    }
    if (!s_drawn || !s_hotkey || vk <= 0) return 0;
    if (!__atomic_load_n(&s_open, __ATOMIC_ACQUIRE)) {
        if (repeat && vk == s_swallow_vk) return 1;   /* still the key that closed it, held */
        s_swallow_vk = 0;
        if (vk != s_hotkey) return 0;
        if (!repeat) menu_open();
        return 1;
    }
    if (repeat && (vk == VK_LEFT_ || vk == VK_RIGHT_ || vk == VK_SPACE_) && on_action()) return 1;
    switch (vk) {
    case VK_UP_:    menu_move(-1, repeat); break;
    case VK_DOWN_:  menu_move(1, repeat); break;
    case VK_LEFT_:  menu_change(-1); break;
    case VK_RIGHT_:
    case VK_SPACE_: menu_change(1); break;
    case VK_RETURN_:
        if (on_action()) {
            if (!repeat) menu_change(1);
            break;
        }   /* else it closes the menu */
        /* fall through */
    case VK_ESCAPE_:
    case VK_BACK_:
        if (!repeat) { s_swallow_vk = vk; ps3_menu_close(); }
        break;
    default:
        if (vk == s_hotkey && !repeat) { s_swallow_vk = vk; ps3_menu_close(); }
        break;   /* anything else: nothing, and not the game's or the window's either */
    }
    return 1;
}

static int circle_confirms(void)   /* input.enter_button, as for the system's questions */
{
    return ps3_settings_ieq(ps3_settings_str("input", "enter_button", NULL, "cross"), "circle");
}

void ps3_menu_pad(uint32_t b, int lx, int ly)
{
    if (!ps3_menu_active()) return;
    const int dx = lx < 64 ? -1 : lx > 192 ? 1 : 0, dy = ly < 64 ? -1 : ly > 192 ? 1 : 0;
    if (!__atomic_load_n(&s_open, __ATOMIC_ACQUIRE)) {
        /* closed: the title gets the pad back once all is let go, or after HOLD_MAX_MS whatever is held */
        lock();
        if (s_hold && ((!b && !dx && !dy) || now_ms() - s_hold_since >= HOLD_MAX_MS))
            __atomic_store_n(&s_hold, 0, __ATOMIC_RELEASE);
        unlock();
        return;
    }
    lock();
    const uint32_t press = s_prev == 0xFFFFFFFFu ? 0u : (b & ~s_prev);   /* held as it opened: no press */
    const int mx = s_prev == 0xFFFFFFFFu ? 0 : dx != s_prev_dx ? dx : 0;
    const int my = s_prev == 0xFFFFFFFFu ? 0 : dy != s_prev_dy ? dy : 0;
    s_prev = b;
    s_prev_dx = dx;
    s_prev_dy = dy;
    const int way = (press & BTN_UP) || my < 0 ? -1 : (press & BTN_DOWN) || my > 0 ? 1 : 0;
    int again = 0;
    if (way) {
        s_way = way;
        s_again = now_ms() + REPEAT_AFTER_MS;
    } else if (s_way && !((b & (s_way < 0 ? BTN_UP : BTN_DOWN)) || dy == s_way)) {
        s_way = 0;
    } else if (s_way && now_ms() >= s_again) {
        again = s_way;
        s_again = now_ms() + REPEAT_EACH_MS;
    }
    unlock();
    if (way) menu_move(way, 0);
    else if ((press & BTN_LEFT) || mx < 0) menu_change(-1);
    else if ((press & BTN_RIGHT) || mx > 0) menu_change(1);
    else if ((press & (circle_confirms() ? BTN_CIRCLE : BTN_CROSS)) && on_action()) menu_change(1);
    else if (press & (BTN_CROSS | BTN_CIRCLE | BTN_START)) ps3_menu_close();
    else if (again) menu_move(again, 1);
}
