/* Link stub for self-contained RSX tests that build rsx_commands.c without the
 * vertex-fetch module: no inline vertex source is ever bound. */
#include "../rsx_vertex_fetch.h"
const rsx_inline_src* g_rsx_inline = 0;
