/* The entries of a FEED packet, the relay's log of a running fight (netplay_late_watch.h; the relay's side is feed.go).
 * One fighter's entries of a block, each against the one before (the first against zeros):
 *   0x80|n       n (1..127) entries equal to the one before
 *   m (1..15)    a changed entry: bit g says that bytes 8g..8g+7 changed; per such group a u8 mask of its changed bytes,
 *                then those bytes
 * No dependency, so tests/unit/test_netplay_feed_native.py compiles it on its own. */
#ifndef NETPLAY_FEED_H
#define NETPLAY_FEED_H
#include <stdint.h>
#include <string.h>

#define NETFEED_ENTRY 32
#define NETFEED_STEPS 255       /* a block's steps are a u8 */

/* Reads n entries of one fighter from b..end into out; what follows them, or NULL when they are malformed. */
static const uint8_t *netfeed_entries(const uint8_t *b, const uint8_t *end, int n, uint8_t out[][NETFEED_ENTRY])
{
    uint8_t e[NETFEED_ENTRY];
    int at = 0;
    memset(e, 0, sizeof(e));
    while (at < n) {
        int op, g, j;
        if (b >= end) return NULL;
        op = *b++;
        if (op & 0x80) {
            int k = op & 0x7F;
            if (!k || at + k > n) return NULL;
            while (k--) memcpy(out[at++], e, NETFEED_ENTRY);
            continue;
        }
        if (!op || op > 15) return NULL;
        for (g = 0; g < NETFEED_ENTRY / 8; g++) {
            int mask;
            if (!(op >> g & 1)) continue;
            if (b >= end) return NULL;
            mask = *b++;
            for (j = 0; j < 8; j++)
                if (mask >> j & 1) {
                    if (b >= end) return NULL;
                    e[8 * g + j] = *b++;
                }
        }
        memcpy(out[at++], e, NETFEED_ENTRY);
    }
    return b;
}
#endif
