/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* The spectator overlay's rules (see spectate_rules.h). */
#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include "spectate_rules.h"

#define WIDE_BOX    (16.0f / 9.0f)  /* the HUD's box when it is centred in a wider picture */
#define EDGE        8.0f            /* free at the HUD's ends */
#define GAP         8.0f            /* free between the plate and the sides */

int spectate_plan(const FightPicture *pic, int fighters, SpecPlan *out)
{
    float half = 320.0f, plate, pad;
    if (!pic || !out || pic->w <= 0.0f || pic->h <= 0.0f || fighters > SPEC_FIGHTERS) return 0;
    memset(out, 0, sizeof(*out));
    out->round = 1.0f;
    if (pic->wide > 0.0f) {
        float a = pic->hud_centred && pic->wide > WIDE_BOX ? WIDE_BOX : pic->wide;
        half = 240.0f * a;
    } else if (pic->stretch) {
        out->round = (pic->h / 480.0f) / (pic->w / 640.0f);
    }
    out->x0 = 320.0f - half;
    out->x1 = 320.0f + half;
    /* the plate takes a part of the room a wide picture adds, the sides the rest */
    plate = 168.0f + (half > 320.0f ? (half - 320.0f) * 0.4f : 0.0f);
    if (plate > 215.0f) plate = 215.0f;
    if (plate > half - EDGE) plate = half - EDGE;
    out->plate_x = 320.0f - plate;
    out->plate_w = 2.0f * plate;
    out->side_l = out->x0 + EDGE;
    out->side_r = out->x1 - EDGE;
    out->side_w = out->plate_x - GAP - out->side_l;
    if (out->side_w < 0.0f) out->side_w = 0.0f;
    if (out->side_w > 220.0f) out->side_w = 220.0f;
    out->avatar_rad = 13.0f;
    pad = 3.0f + out->avatar_rad;
    /* a round thing taller than wide in units (a window narrower than 4:3, stretched) must not leave the plate */
    if (out->avatar_rad * out->round + 1.0f > pad) out->avatar_rad = (pad - 1.0f) / out->round;
    out->avatar_y = SPEC_BAR_Y + SPEC_BAR_H * 0.5f;
    out->avatar_l = out->plate_x + pad;
    out->avatar_r = out->plate_x + out->plate_w - pad;
    out->score_w = 18.0f;
    out->score_h = 17.0f;
    out->score_y = SPEC_BAR_Y + SPEC_BAR_H - out->score_h - 2.0f;
    out->score_l = 320.0f - 3.0f - out->score_w;
    out->score_r = 320.0f + 3.0f;
    out->name_l = out->avatar_l + pad + 2.0f;
    out->name_r = out->avatar_r - pad - 2.0f;
    out->name_w = out->score_l - 6.0f - out->name_l;
    out->note_y = 84.0f;
    out->chat_dx = out->x0;
    out->chat_dy = fighters > 2 ? -88.0f : 0.0f;     /* the third fighter's panel stands in that corner (y 360..444) */
    out->hint_y = 459.0f;
    return 1;
}

int spectate_set(SpecSet *s, uint32_t fight, const SpecSetNow *now)
{
    int game, i;
    if (!s) return 0;
    if (fight != s->fight) {
        if (s->have) { s->seen_match = s->match; s->seen_game = s->game; }
        s->fight = fight;
        s->have = 0;
        s->match = 0;
        s->best_of = s->game = s->wins[0] = s->wins[1] = 0;
    }
    if (!fight || s->have || !now || !now->match) return 0;
    game = now->game;
    for (i = 0; i < 2; i++) s->wins[i] = now->wins[i] < 0 ? 0 : now->wins[i];
    if (!now->playing) {
        /* the players are past this fight already: it is the last finished game, its win not shown yet */
        if (now->games <= 0) return 0;
        if (!now->over) game--;
        if ((now->last_winner == 0 || now->last_winner == 1) && s->wins[now->last_winner] > 0) s->wins[now->last_winner]--;
    }
    s->match = now->match;
    s->best_of = now->best_of;
    s->game = game < 1 ? 1 : game;
    s->have = 1;
    return 1;
}

int spectate_needed(int best_of) { return best_of > 0 ? best_of / 2 + 1 : 0; }

int spectate_headline(const char *round, int best_of, int game, char *out, int size)
{
    int n, i;
    if (!out || size <= 0) return 0;
    n = snprintf(out, (size_t)size, "%s", round && *round ? round : "TOURNAMENT");
    if (n >= size) n = size - 1;
    for (i = 0; i < n; i++) if ((unsigned char)out[i] < 0x80) out[i] = (char)toupper((unsigned char)out[i]);
    if (best_of > 0 && n < size) n += snprintf(out + n, (size_t)(size - n), "  -  BEST OF %d", best_of);
    if (n >= size) return size - 1;
    if (game > 0) n += snprintf(out + n, (size_t)(size - n), "  -  GAME %d", game);
    return n >= size ? size - 1 : n;
}

int spectate_joined(int late, unsigned match, int game, unsigned prev_match, int prev_game, char *out, int size)
{
    if (!out || size <= 0) return 0;
    out[0] = 0;
    if (!match) {
        if (!late) return 0;
        snprintf(out, (size_t)size, "You joined during the fight");
        return 1;
    }
    /* the games before this one were watched: nothing was missed but, late, this one's start */
    if (!late && (game <= 1 || (prev_match == match && prev_game + 1 >= game))) return 0;
    if (game <= 1) snprintf(out, (size_t)size, "You joined during game 1");
    else snprintf(out, (size_t)size, "You joined at game %d", game);
    return 1;
}

const char *spectate_chat_note(unsigned match, int over)
{
    return match && !over ? "The two players do not see this" : "The fighters see it too";
}

int spectate_keys(SpecKeys *k, int hide, int leave, int busy, uint64_t now)
{
    if (!k) return 0;
    if (k->armed_at && (now < k->armed_at || now - k->armed_at >= SPEC_LEAVE_MS)) k->armed_at = 0;
    if (busy) { k->armed_at = 0; return 0; }
    if (hide) {
        k->hidden = !k->hidden;
        k->note_at = k->hidden ? now : 0;
        k->armed_at = 0;
        return 0;
    }
    if (!leave || k->hidden) return 0;
    if (k->armed_at) { k->armed_at = 0; return 1; }
    k->armed_at = now;
    return 0;
}

int spectate_note_up(const SpecKeys *k, uint64_t now)
{
    return k && k->hidden && k->note_at && now >= k->note_at && now - k->note_at < SPEC_NOTE_MS;
}

int spectate_leave_armed(const SpecKeys *k, uint64_t now)
{
    return k && !k->hidden && k->armed_at && now >= k->armed_at && now - k->armed_at < SPEC_LEAVE_MS;
}
