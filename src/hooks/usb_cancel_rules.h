/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* Is a USB request (URB) still on its endpoint's queue? Game-free, so it has a native test
 * (tests/unit/test_usb_cancel_native.py). Used by the cancel of the XDK's USB driver, src/recomp_manual.c.
 *
 * An endpoint (ED, OHCI 1.0a): +4 TailP, +8 HeadP (the low four bits are flags). A transfer descriptor (TD): +8 the
 * next one, +0x18 the request it belongs to. HeadP, TailP and the links are physical: `base` + value is the guest
 * address. The descriptor at TailP is an empty placeholder that belongs to nobody. */
#ifndef USB_CANCEL_RULES_H
#define USB_CANCEL_RULES_H
#include <stdint.h>

#define USB_CANCEL_MAX_TDS 256      /* more than the driver's whole pool puts on one endpoint: a broken list */

typedef uint32_t (*usb_cancel_read)(uint32_t guest_va);     /* 32 bits; an address that is no memory reads as ~0 */

static int usb_cancel_request_queued(usb_cancel_read rd, uint32_t base, uint32_t ed, uint32_t urb)
{
    uint32_t tail = rd(ed + 4) & ~0xFu, at = rd(ed + 8) & ~0xFu;
    int n;
    for (n = 0; n < USB_CANCEL_MAX_TDS; n++) {
        if (!at || at == tail || at == ~0xFu) return 0;     /* ~0: a freed descriptor's link */
        if (rd(base + at + 0x18) == urb) return 1;
        at = rd(base + at + 8) & ~0xFu;
    }
    return 0;
}
#endif
