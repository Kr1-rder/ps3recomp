/* The frame rate panel over the picture (display.show_fps = overlay, or compact for its one line): painted by the
 * processor into a small image the renderer lays over the picture. No renderer in it, so a test can draw it. Windows. */
#ifndef RSX_PANEL_H
#define RSX_PANEL_H

#include <stdint.h>
#include "rsx_look.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RSX_PANEL_LOADS 5        /* CPU, GPU, PPU, SPU, RSX */
#define RSX_PANEL_W 216.0f       /* the panel's width at 720 lines */

typedef struct {
    double fps, ms;              /* 0: not known yet */
    int load[RSX_PANEL_LOADS];   /* percent */
    const float* ft;             /* the last frames' times in ms, a ring of n (even, at most 256); 0: none yet */
    int n, at;                   /* at: the ring's next slot */
    int compact;                 /* the one line */
    const char* key;             /* the key that folds it, for the panel's foot; NULL or "": none */
} RsxPanel;

/* The font family of its text, a string that lives as long as the process; Segoe UI until it is called. */
void rsx_panel_font(const wchar_t* family);

/* Paint it at scale k (the window's lines / 720) into rgba, premultiplied, red in the low byte, rows `stride` pixels
 * apart, at most maxw x maxh; its size comes back in *w, *h (0 when it cannot be painted). One thread at a time. */
void rsx_panel_paint(const RsxPanel* p, float k, uint32_t* rgba, int stride, int maxw, int maxh, int* w, int* h);

/* The settings menu and the system's questions in the panel's look, for a port to hand to rsx_look_set: name is the
 * menu's heading, head the font family of the headings (NULL: the panel's); both are kept by pointer. */
const RsxLook* rsx_panel_look(const char* name, const wchar_t* head);

#ifdef __cplusplus
}
#endif
#endif
