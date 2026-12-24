/* cc -std=gnu17 -I include -ffunction-sections -fdata-sections -Wl,--gc-sections \
 *    libs/network/tests/test_np_signal_frame.c -o /tmp/test_np_signal_frame && /tmp/test_np_signal_frame
 *
 * The signaling client's receive buffer: a frame that fills it is read, and one that says it is longer ends the
 * connection instead of waiting for the rest forever. */
#include "../np_signal_client.c"
#include <assert.h>

int main(void)
{
    static uint8_t buf[RX_MAX + 16];
    for (int over = 0; over < 2; over++) {
        int sv[2];
        assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
        npsig_client* c = calloc(1, sizeof *c);
        c->s = sv[0];
        set_nonblocking(c->s, 1);
        const unsigned n = RX_MAX - 2 + (over ? 8 : 0);
        buf[0] = (uint8_t)(n >> 8);
        buf[1] = (uint8_t)n;
        assert(write(sv[1], buf, n + 2) == (ssize_t)(n + 2));
        const int r = fill(c);
        assert(over ? r == -1 && c->dead : r == 0 && !c->dead && frame_len(c) == RX_MAX);
        close(sv[0]); close(sv[1]);
        free(c);
    }
    puts("[PASS] signaling frames at and over the receive buffer");
    return 0;
}
