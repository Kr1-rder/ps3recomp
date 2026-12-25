/* A port's own look for the settings menu (sys_menu.h) and the system's questions (sys_dialog.h). Without one, or when a
 * painter returns 0, the renderer draws them as it always has. */
#ifndef PS3RECOMP_RSX_LOOK_H
#define PS3RECOMP_RSX_LOOK_H

#include <stdint.h>
#include "../system/sys_dialog.h"
#include "../system/sys_menu.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct RsxLook {
    /* Paint it into rgba: premultiplied, red in the lowest byte, rows `stride` pixels apart, zeroed before. win_h: the
     * window's height. *w, *h: the size painted, at most maxw x maxh; it is shown in the middle, the picture behind
     * it dimmed. 0: not painted. Called by the presenting thread, only when what it shows has changed. */
    int (*question)(const PS3SysDialog* d, unsigned win_h, uint32_t* rgba, int stride, int maxw, int maxh, int* w, int* h);
    int (*menu)(const PS3MenuView* m, unsigned win_h, uint32_t* rgba, int stride, int maxw, int maxh, int* w, int* h);
} RsxLook;

/* Before the renderer starts. look must live as long as the process; NULL for none. */
void rsx_look_set(const RsxLook* look);

#ifdef __cplusplus
}
#endif

#endif /* PS3RECOMP_RSX_LOOK_H */
