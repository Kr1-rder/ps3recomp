/*
 * ps3recomp - a port's settings menu over the title's picture
 *
 * A key (system.menu_key, F1 unless a port or the player says otherwise) opens a short list of the port's own settings
 * over the game, as the PS3's in-game XMB opens over a title. While it is up the title's pad reads come back with
 * nothing pressed (cellPad asks ps3_menu_active), so neither the keyboard nor a controller reaches the game, and the
 * title keeps running behind it. Up and Down pick a setting, Left and Right change it, Enter, Esc or the key again
 * close it; on a controller the D-pad and the confirm and back buttons do the same once it is open. Up or Down held
 * goes on through the list and stops at its end; Left and Right change once a press on a controller.
 *
 * Two kinds of setting:
 *   live         the renderer can change it while the game runs: it registers an apply callback, called with the
 *                new value as the player changes it (and a get callback for what is in use now, read at each open);
 *   next start   anything the renderer builds at start (resolution, upscaler, pipelines): shown and changed here,
 *                and only written to the settings file, labelled as applying at the next start.
 * Every change is written to the settings file the port loaded (ps3_settings_path), under the same section and key
 * the port's own settings window uses, when the menu closes. The file is edited as text, its other lines and comments
 * kept, the way ps3_settings_save keeps them; the runtime's settings in memory are not touched (ps3_settings_set is
 * for the start-up thread only).
 *
 * Who calls what:
 *   the port and the renderer, at start   ps3_menu_add
 *   the renderer                          ps3_menu_drawn, ps3_menu_set_hotkey, ps3_menu_state, ps3_menu_view
 *   the window                            ps3_menu_key
 *   cellPad                               ps3_menu_active, ps3_menu_pad
 * Nothing is drawn and no key is taken until a renderer says it can draw (ps3_menu_drawn) and a hotkey is set.
 */
#ifndef PS3RECOMP_SYS_MENU_H
#define PS3RECOMP_SYS_MENU_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PS3_MENU_MAX_ITEMS  64
#define PS3_MENU_MAX_VALUES 16
#define PS3_MENU_MAX_GROUPS 8
#define PS3_MENU_ROWS       (PS3_MENU_MAX_ITEMS + PS3_MENU_MAX_GROUPS + 1)   /* the items and the headings */

/* A live setting's new value (one of the item's values); called on the thread that changed it (the window's, or a
 * pad reader's), so it must only store the value or post it to where it is used. */
typedef void (*PS3MenuApply)(const char* value);
/* A live setting's value in use now, or NULL to keep what the menu has. */
typedef const char* (*PS3MenuGet)(void);

/* Add a setting. values[i] is written to the file, names[i] is shown (NULL: the values are shown); n is 1 to
 * PS3_MENU_MAX_VALUES. def is the value when the file has none and the runtime's settings give none. apply NULL makes
 * it a next-start setting. The strings are kept by pointer: they must live as long as the process (a port's tables).
 * Returns the item's index, or -1 (the list is full, the arguments are bad, or section.key is already in it). */
int ps3_menu_add(const char* section, const char* key, const char* label, const char* const* values,
                 const char* const* names, int n, const char* def, PS3MenuApply apply, PS3MenuGet get);

/* Make an item (ps3_menu_add's index) one that does something once, such as leaving the game: its apply does it on the
 * value that says so. Never written to the file, not changed by a key held down, back at its first value when the cursor
 * leaves it, and Enter or the confirm button moves it on, as Right does, where on other rows they close the menu. */
void ps3_menu_action(int item);

/* The port's own headings, in the order shown, in place of the two kinds above: each with the settings under it, as
 * "section.key" strings ending in NULL. A setting none names comes last, under "Other". Before the game runs; groups
 * must live as long as the process. */
typedef struct PS3MenuGroup {
    const char* name;
    const char* const* items;
} PS3MenuGroup;
void ps3_menu_groups(const PS3MenuGroup* groups, int n);

/* The renderer can draw the menu. */
void ps3_menu_drawn(void);
/* The key that opens and closes it, a Windows virtual-key code; 0 none (the menu cannot open). */
void ps3_menu_set_hotkey(int vk);

/* 0 while closed; else a number that changes whenever what is drawn changes. One atomic load while closed. */
unsigned ps3_menu_state(void);
/* Open, or just closed with keys or buttons still held: the title is handed nothing. One atomic load. */
int ps3_menu_active(void);

/* A setting of the menu's changed from outside it, by a key of its own: applied at once if it is a live one, and written
 * to the settings file as closing the menu would. 0: the menu has no such setting, or no such value of it. */
int ps3_menu_set(const char* section, const char* key, const char* value);

/* What to draw. */
typedef struct PS3MenuRow {
    char label[64];            /* UTF-8 */
    char value[64];            /* the shown value; "" for a heading */
    int  heading;              /* a heading row: not selectable */
    int  live;                 /* applies at once (else at the next start) */
    int  changed;              /* changed in this menu since the game started */
} PS3MenuRow;
typedef struct PS3MenuView {
    char title[48];
    int  nrows;
    PS3MenuRow row[PS3_MENU_ROWS];
    int  cursor;               /* the row the cursor is on, -1 none */
    char note[96];             /* a line about the row under the cursor */
    char hint[96];             /* the keys */
} PS3MenuView;
/* The menu as it is now, copied into *out; 0 if it is closed. */
int ps3_menu_view(PS3MenuView* out);

/* The window: a key went down (a Windows virtual-key code; repeat: Windows' auto-repeat of a held key). 1 if the menu
 * took it: the hotkey always (when the menu can open), and every key while the menu is open. */
int ps3_menu_key(int vk, int repeat);
/* cellPad: port 0's report while ps3_menu_active, buttons packed (DIGITAL2 << 8) | DIGITAL1, the left stick 0..255. */
void ps3_menu_pad(uint32_t buttons, int lx, int ly);
/* The port's own use of Esc while the menu is closed, or NULL (the default): then Esc is the window's. Called once a
 * press, on the window's thread, so it must not wait there. The Esc that closed the menu or a question is not a press. */
#define PS3_MENU_HAS_ESCAPE 1
void ps3_menu_set_escape(void (*escape)(void));
/* Close it (its changes saved), e.g. for a system question that needs the screen. */
void ps3_menu_close(void);

/* --- the parts with no state, for the tests ------------------------------------------------------------------------ */

/* The next value index from cur (-1: a value not in the list) one step in dir (-1 or 1), wrapping. */
int ps3_menu_cycle(int cur, int n, int dir);
/* The first row to show of nrows with visible of them on screen, the cursor on cursor, the first shown before
 * prev_first: it moves only as far as it must to keep the cursor and the row above it (a heading, often) in view. */
int ps3_menu_first_row(int nrows, int cursor, int visible, int prev_first);
/* section.key in an INI text, as ps3_settings reads it: copied into out (n bytes), 1; 0 if it has none. */
int ps3_menu_ini_get(const char* text, const char* section, const char* key, char* out, size_t n);
/* The INI text with section.key set to value, as ps3_settings_set changes a line: the line in place (its key's
 * spelling and a comment after the value kept), else added at the end of its section, else a new section at the end.
 * Lines end in '\n'. malloc'd; NULL when out of memory. */
char* ps3_menu_ini_put(const char* text, const char* section, const char* key, const char* value);

#ifdef __cplusplus
}
#endif

#endif /* PS3RECOMP_SYS_MENU_H */
