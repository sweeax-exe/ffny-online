/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/*
 * Voice chat in online rooms (voice.h).
 *
 * The relay already forwards DATA from a room member to every other member, in any phase, so a
 * voice packet is one more DATA payload type and the server needs nothing new. 16 kHz mono,
 * 40 ms (640 samples) a packet, IMA ADPCM (4 bits a sample: 320 bytes, about 8 KB/s while a
 * player talks, nothing while they don't); no codec library to ship. A spectator (spectator mode)
 * hears the room the same way and never talks: no microphone, nothing sent; the relay forwards the
 * players' voice to the room's spectators and nothing a spectator sends.
 *
 * A thread of its own polls every 10 ms. While this PC is in a room it keeps the default speakers
 * fed (waveOut, 20 ms blocks, at most 80 ms queued) with the talkers mixed from a ring each; it
 * opens the default microphone (waveIn, 40 ms blocks) at the first push-to-talk press (open
 * microphone: at once), sends the frames it should, and closes both when the room is left.
 * Packets arrive on the netplay thread and go into the slot's ring; a ring more than 240 ms
 * behind drops its oldest audio, so a late burst cannot build up delay. winmm, not SDL: the
 * game's SDL is built without audio, and winmm needs nothing more on the players' PCs.
 * RECOMP_VOICE_TEST_TONE=1 (tests) sends a tone in place of the microphone, all the time.
 */
#include "voice.h"
#include "recomp_settings.h"

#if defined(_WIN32) || DEFJAM_ONLINE_POSIX
#include "netplay.h"
#include "social.h"
#include "rts_social.h"
#include "rts_social_rules.h"
#include "voice_mute.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
/* Linux and macOS: winmm's waveOut/waveIn on SDL3 audio (winmm_sdl.h), the keys from SDL. */
#include "host.h"
#include "winmm_sdl.h"
#include <SDL3/SDL.h>
int host_posix_key_held(int vk);
int host_macos_microphone(void);    /* src/host_macos.m */
#ifndef VK_LSHIFT              /* the Win32 codes the push-to-talk key names use (host_posix_keys.c gives these) */
#define VK_LSHIFT   0xA0
#define VK_RSHIFT   0xA1
#define VK_LCONTROL 0xA2
#define VK_RCONTROL 0xA3
#define VK_LMENU    0xA4
#define VK_RMENU    0xA5
#endif
#ifndef VK_XBUTTON1
#define VK_XBUTTON1 0x05
#define VK_XBUTTON2 0x06
#endif
#endif
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#if defined(_WIN32)
#include <mmsystem.h>
#pragma comment(lib, "winmm.lib")
#endif
#include "input_host.h"

#define RATE        16000
#define FRAME       640                 /* samples: 40 ms */
#define FRAME_BYTES (FRAME * 2)
#define SLOTS       NETPLAY_ROOM_SLOTS  /* relay room slots 0..9 (King of the Hill rooms hold ten) */
#define TALK_MS     300                 /* "talking" this long after a packet */
#define OPEN_HANG   12                  /* open microphone: frames sent after the voice stops (480 ms) */

/* ---- IMA ADPCM ------------------------------------------------------------------------------ */

static const int k_step[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97,
    107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
    876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871,
    5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623,
    27086, 29794, 32767 };
static const int k_index[16] = { -1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8 };

typedef struct { int pred, index; } Adpcm;

static int adpcm_nibble(Adpcm *s, int sample)
{
    int step = k_step[s->index], diff = sample - s->pred, code = 0, delta = step >> 3;
    if (diff < 0) { code = 8; diff = -diff; }
    if (diff >= step) { code |= 4; diff -= step; delta += step; }
    if (diff >= step >> 1) { code |= 2; diff -= step >> 1; delta += step >> 1; }
    if (diff >= step >> 2) { code |= 1; delta += step >> 2; }
    s->pred += code & 8 ? -delta : delta;
    if (s->pred > 32767) s->pred = 32767;
    if (s->pred < -32768) s->pred = -32768;
    s->index += k_index[code];
    if (s->index < 0) s->index = 0;
    if (s->index > 88) s->index = 88;
    return code;
}

static int adpcm_sample(Adpcm *s, int code)
{
    int step = k_step[s->index], delta = step >> 3;
    if (code & 4) delta += step;
    if (code & 2) delta += step >> 1;
    if (code & 1) delta += step >> 2;
    s->pred += code & 8 ? -delta : delta;
    if (s->pred > 32767) s->pred = 32767;
    if (s->pred < -32768) s->pred = -32768;
    s->index += k_index[code];
    if (s->index < 0) s->index = 0;
    if (s->index > 88) s->index = 88;
    return s->pred;
}

/* ---- state ---------------------------------------------------------------------------------- */

#define MIX         320                 /* output blocks of 20 ms */
#define OUT_BUFS    4                   /* at most 80 ms queued for the speakers */
#define IN_BUFS     4
#define RING        RATE                /* 1 s of each talker */
#define MAX_BEHIND  (RATE * 240 / 1000) /* more than this queued: drop the oldest */
#define KEEP        (RATE * 80 / 1000)

static SRWLOCK s_lock = SRWLOCK_INIT;           /* the talkers' rings, against the netplay thread */
static int16_t s_ring[SLOTS][RING];
static unsigned s_rd[SLOTS], s_wr[SLOTS];       /* samples read and written, counted on (mod RING) */
static HWAVEOUT s_out;
static WAVEHDR s_ohdr[OUT_BUFS];
static int16_t s_obuf[OUT_BUFS][MIX * 2];   /* mono, or stereo in Run the Streets (s_stereo) */
static HWAVEIN s_in;
static WAVEHDR s_ihdr[IN_BUFS];
static int16_t s_ibuf[IN_BUFS][FRAME];
static int s_in_next;
static volatile LONG s_open;                    /* playback is up: packets are played */
static ULONGLONG s_heard[SLOTS];                /* when a packet from the slot last came */
static uint16_t s_seq_in[SLOTS];
static int s_seq_seen[SLOTS];
static volatile LONG s_sending;                 /* this PC sends right now */
/* What each room slot plays at, in percent (0 muted): worked out from who sits in the slot now (their name, their
 * account when the relay named it) against the session's mutes (voice_mute.h) and the social mute/block lists, so a
 * mute follows the player, not the slot: into the next room, after a rejoin, onto another relay. Kept for the audio
 * thread; refreshed on every block for the slots that are talking. */
static int s_slot_pct[SLOTS] = { 100, 100, 100, 100, 100, 100, 100, 100, 100, 100 };
static int s_mic_failed, s_mic_blocked, s_out_failed;
static INIT_ONCE s_once = INIT_ONCE_STATIC_INIT;
static const WAVEFORMATEX k_format = { WAVE_FORMAT_PCM, 1, RATE, RATE * 2, 2, 16, 0 };
/* Run the Streets (rts_social.h): the speakers are fed in stereo, each talker at the gain and pan of the distance and
 * direction between their fighter and this PC's (proximity voice); elsewhere mono, exactly as before. */
static const WAVEFORMATEX k_format_stereo = { WAVE_FORMAT_PCM, 2, RATE, RATE * 4, 4, 16, 0 };
static int s_stereo;
/* tests (RECOMP_VOICE_LEVELS, or the test tone): each second, per room slot, the loudest sample that came in and the
 * loudest that went to the speakers after the mutes and volumes (a muted talker: 0 out, the same in) */
static int s_lvl_in[SLOTS], s_lvl_out[SLOTS];
static ULONGLONG s_lvl_at;
static float s_prox_l[SLOTS], s_prox_r[SLOTS];  /* the last block's channel gains, ramped from to avoid clicks */

/* "T", "V", "F5", "Mouse4", "Tab", "CapsLock", "LAlt" ...: the key as a Windows virtual-key code, 0 if unknown */
static int key_code(const char *name)
{
    static const struct { const char *name; int vk; } named[] = {
        { "tab", VK_TAB }, { "capslock", VK_CAPITAL }, { "space", VK_SPACE }, { "lalt", VK_LMENU },
        { "ralt", VK_RMENU }, { "alt", VK_MENU }, { "lshift", VK_LSHIFT }, { "rshift", VK_RSHIFT },
        { "lctrl", VK_LCONTROL }, { "rctrl", VK_RCONTROL }, { "mouse3", VK_MBUTTON }, { "mouse4", VK_XBUTTON1 },
        { "mouse5", VK_XBUTTON2 }, { "insert", VK_INSERT }, { "home", VK_HOME }, { "end", VK_END },
        { "pageup", VK_PRIOR }, { "pagedown", VK_NEXT }, { "delete", VK_DELETE },
    };
    size_t i;
    if (!name || !*name) return 0;
    if (!name[1] && isalnum((unsigned char)name[0])) return toupper((unsigned char)name[0]);
    if ((name[0] == 'F' || name[0] == 'f') && isdigit((unsigned char)name[1])) {
        int n = atoi(name + 1);
        if (n >= 1 && n <= 24) return VK_F1 + n - 1;
    }
    for (i = 0; i < sizeof(named) / sizeof(named[0]); i++)
        if (!_stricmp(name, named[i].name)) return named[i].vk;
    return 0;
}

/* the key is down and the game's window has the focus */
static int key_held(int vk)
{
#if !defined(_WIN32)
    return host_posix_key_held(vk);
#else
    HWND fg = GetForegroundWindow();
    DWORD pid = 0;
    if (!vk || !fg) return 0;
    GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId() && (GetAsyncKeyState(vk) & 0x8000) != 0;
#endif
}

/* the controller's push-to-talk button (online.voice_pad) is held on this PC's pads (a player's wish:
 * "map a ptt button on the controller", 2026-10-23); 0 when it is off */
/* The physical button, from any pad, before the button mapping: the mapped state the game reads is
 * blank while the online screens are open (the overlay has the pad), so in a room push-to-talk on
 * the controller never fired (build 24, the owner's test). */
static int pad_held(void)
{
    static const int sources[] = { INPUT_SRC_NONE, INPUT_SRC_BACK, INPUT_SRC_LEFT_STICK_CLICK,
                                   INPUT_SRC_RIGHT_STICK_CLICK, INPUT_SRC_DPAD_UP, INPUT_SRC_DPAD_DOWN };
    int which = voice_pad_button(), slot;
    if (which <= 0 || which >= (int)(sizeof(sources) / sizeof(sources[0]))) return 0;
    for (slot = 0; slot < 4; slot++) {
        InputRaw raw;
        if (xbox_HostInputRawPad(slot, &raw) && raw.src[sources[which]] >= 16384) return 1;
    }
    return 0;
}

/* ---- the speakers: open while in a room, fed 20 ms at a time ---------------------------------- */

static void close_mic(void)
{
    int i;
    if (!s_in) return;
    waveInReset(s_in);
    for (i = 0; i < IN_BUFS; i++) waveInUnprepareHeader(s_in, &s_ihdr[i], sizeof(WAVEHDR));
    waveInClose(s_in);
    s_in = NULL;
}

static void close_all(void)
{
    int i;
    InterlockedExchange(&s_open, 0);
    if (s_out) {
        waveOutReset(s_out);
        for (i = 0; i < OUT_BUFS; i++) waveOutUnprepareHeader(s_out, &s_ohdr[i], sizeof(WAVEHDR));
        waveOutClose(s_out);
        s_out = NULL;
    }
    close_mic();
    InterlockedExchange(&s_sending, 0);
    AcquireSRWLockExclusive(&s_lock);
    memset(s_rd, 0, sizeof(s_rd));
    memset(s_wr, 0, sizeof(s_wr));
    memset(s_seq_seen, 0, sizeof(s_seq_seen));
    ReleaseSRWLockExclusive(&s_lock);
}

static int open_playback(void)
{
    int i;
    MMRESULT r;
    if (s_out_failed) return 0;
    s_stereo = rts_social_voice_stereo();
    for (i = 0; i < SLOTS; i++) s_prox_l[i] = s_prox_r[i] = 1.0f;
    r = waveOutOpen(&s_out, WAVE_MAPPER, s_stereo ? &k_format_stereo : &k_format, 0, 0, CALLBACK_NULL);
    if (r != MMSYSERR_NOERROR) {
        s_out = NULL;
        s_out_failed = 1;
        fprintf(stderr, "[VOICE] no playback device (waveOutOpen %u)\n", (unsigned)r);
        return 0;
    }
    for (i = 0; i < OUT_BUFS; i++) {
        memset(&s_ohdr[i], 0, sizeof(WAVEHDR));
        s_ohdr[i].lpData = (LPSTR)s_obuf[i];
        s_ohdr[i].dwBufferLength = MIX * 2 * (s_stereo ? 2 : 1);
        waveOutPrepareHeader(s_out, &s_ohdr[i], sizeof(WAVEHDR));
        s_ohdr[i].dwFlags |= WHDR_DONE;         /* free to fill */
    }
    InterlockedExchange(&s_open, 1);
    fprintf(stderr, "[VOICE] in a room: voice chat on%s\n", s_stereo ? " (stereo: proximity voice in Run the Streets)" : "");
    return 1;
}

/* every free output block: the talkers' next 20 ms, mixed (silence when nobody talks). In stereo (Run the Streets)
 * each talker goes in at their proximity gain and pan (rts_social_voice: 1 and the middle outside its fights), ramped
 * across the block from the last one's, so a talker walking away fades without steps. */
/* who sits in a room slot: its name in the room's list and, once they wrote a line, their account */
static int slot_who(int slot, char *name, int size, unsigned *account)
{
    name[0] = 0;
    *account = 0;
    if (!netplay_room_name(slot, name, size)) return 0;
    *account = netplay_room_account(slot);
    vmute_learn(name, *account);        /* a player muted by name is muted by account from now on */
    return 1;
}

static int slot_percent(int slot)
{
    char name[25];
    unsigned account;
    int pct;
    if (!slot_who(slot, name, sizeof(name), &account)) return 100;
    pct = vmute_percent(name, account);
    if (pct && social_player_muted(name, account)) pct = 0;     /* muted or blocked in the social features */
    return pct;
}

static void log_levels(void)
{
    static int on = -1;
    ULONGLONG now = GetTickCount64();
    int k;
    if (on < 0) on = getenv("RECOMP_VOICE_LEVELS") != NULL || getenv("RECOMP_VOICE_TEST_TONE") != NULL;
    if (!on || now - s_lvl_at < 1000) return;
    s_lvl_at = now;
    for (k = 0; k < SLOTS; k++) {
        if (!s_lvl_in[k] && !s_lvl_out[k]) continue;
        fprintf(stderr, "[VOICE] level slot %d: in %d out %d\n", k, s_lvl_in[k], s_lvl_out[k]);
        s_lvl_in[k] = s_lvl_out[k] = 0;
    }
}

static void feed_speakers(void)
{
    float gain = (float)recomp_settings_get("online", "voice_volume", 100) / 100.0f;
    ULONGLONG now = GetTickCount64();
    int b, i, k;
    log_levels();
    for (b = 0; b < OUT_BUFS; b++) {
        float mix[MIX * 2];
        if (!(s_ohdr[b].dwFlags & WHDR_DONE)) continue;
        memset(mix, 0, sizeof(mix));
        for (k = 0; k < SLOTS; k++)         /* before the ring's lock: this takes the netplay and social locks */
            if (s_wr[k] != s_rd[k] || (s_heard[k] && now - s_heard[k] < 2000)) s_slot_pct[k] = slot_percent(k);
        AcquireSRWLockExclusive(&s_lock);
        for (k = 0; k < SLOTS; k++) {
            unsigned have = s_wr[k] - s_rd[k], n = have < MIX ? have : MIX;
            float pv = (float)s_slot_pct[k] / 100.0f;
            if (!s_slot_pct[k]) {           /* muted: what they say is thrown away, not queued for later */
                for (i = 0; i < (int)have; i++)     /* (the level log still sees what came in) */
                    if (abs(s_ring[k][(s_rd[k] + (unsigned)i) % RING]) > s_lvl_in[k]) s_lvl_in[k] = abs(s_ring[k][(s_rd[k] + (unsigned)i) % RING]);
                s_rd[k] = s_wr[k];
                continue;
            }
            if (!s_stereo) {
                for (i = 0; i < (int)n; i++) {
                    int raw = s_ring[k][(s_rd[k] + (unsigned)i) % RING];
                    float v = raw * pv;
                    mix[i] += v;
                    if (abs(raw) > s_lvl_in[k]) s_lvl_in[k] = abs(raw);
                    if ((int)fabsf(v * gain) > s_lvl_out[k]) s_lvl_out[k] = (int)fabsf(v * gain);
                }
            } else {
                float pg = 1.0f, pan = 0.0f, l, r, l0 = s_prox_l[k], r0 = s_prox_r[k];
                if (n) rts_social_voice(k, &pg, &pan);
                rts_voice_balance(pan, &l, &r);
                l *= pg;
                r *= pg;
                for (i = 0; i < (int)n; i++) {
                    float t = (float)(i + 1) / (float)MIX, v = s_ring[k][(s_rd[k] + (unsigned)i) % RING] * pv;
                    mix[2 * i] += v * (l0 + (l - l0) * t);
                    mix[2 * i + 1] += v * (r0 + (r - r0) * t);
                    if (abs(s_ring[k][(s_rd[k] + (unsigned)i) % RING]) > s_lvl_in[k]) s_lvl_in[k] = abs(s_ring[k][(s_rd[k] + (unsigned)i) % RING]);
                    if ((int)fabsf(v * gain * (l0 > r0 ? l0 : r0)) > s_lvl_out[k]) s_lvl_out[k] = (int)fabsf(v * gain * (l0 > r0 ? l0 : r0));
                }
                s_prox_l[k] = l;
                s_prox_r[k] = r;
            }
            s_rd[k] += n;
        }
        ReleaseSRWLockExclusive(&s_lock);
        for (i = 0; i < MIX * (s_stereo ? 2 : 1); i++) {
            float v = mix[i] * gain;
            s_obuf[b][i] = (int16_t)(v > 32767.0f ? 32767 : v < -32768.0f ? -32768 : v);
        }
        s_ohdr[b].dwFlags &= ~WHDR_DONE;
        waveOutWrite(s_out, &s_ohdr[b], sizeof(WAVEHDR));
    }
}

static int open_mic(void)
{
    int i;
    MMRESULT r;
    if (s_in) return 1;
    if (s_mic_failed) return 0;
#if defined(__APPLE__)
    {   /* macOS asks the player the first time a program wants the microphone, so here: at the first use of voice chat */
        int allowed = host_macos_microphone();
        if (!allowed) return 0;             /* its question is on the screen: look again at the next press */
        if (allowed < 0) {
            s_mic_failed = s_mic_blocked = 1;
            fprintf(stderr, "[VOICE] macOS does not let the game use the microphone\n");
            return 0;
        }
    }
#endif
    r = waveInOpen(&s_in, WAVE_MAPPER, &k_format, 0, 0, CALLBACK_NULL);
    if (r != MMSYSERR_NOERROR) {
        s_in = NULL;
        s_mic_failed = 1;       /* once a session: no microphone, or Windows denies it (privacy settings) */
        fprintf(stderr, "[VOICE] no microphone (waveInOpen %u)\n", (unsigned)r);
        return 0;
    }
    for (i = 0; i < IN_BUFS; i++) {
        memset(&s_ihdr[i], 0, sizeof(WAVEHDR));
        s_ihdr[i].lpData = (LPSTR)s_ibuf[i];
        s_ihdr[i].dwBufferLength = FRAME_BYTES;
        waveInPrepareHeader(s_in, &s_ihdr[i], sizeof(WAVEHDR));
        waveInAddBuffer(s_in, &s_ihdr[i], sizeof(WAVEHDR));
    }
    s_in_next = 0;
    waveInStart(s_in);
    fprintf(stderr, "[VOICE] microphone open\n");
    return 1;
}

/* the next recorded 40 ms, or 0 while none is ready */
static int read_mic(int16_t *pcm)
{
    WAVEHDR *h = &s_ihdr[s_in_next];
    int ok;
    if (!s_in || !(h->dwFlags & WHDR_DONE)) return 0;
    ok = h->dwBytesRecorded == FRAME_BYTES;
    if (ok) memcpy(pcm, s_ibuf[s_in_next], FRAME_BYTES);
    h->dwFlags &= ~WHDR_DONE;
    h->dwBytesRecorded = 0;
    waveInAddBuffer(s_in, h, sizeof(WAVEHDR));
    s_in_next = (s_in_next + 1) % IN_BUFS;
    return ok ? 1 : -1;
}

/* ---- receiving ------------------------------------------------------------------------------ */

void voice_on_packet(int slot, const uint8_t *p, int len)
{
    int16_t pcm[FRAME];
    Adpcm st;
    uint16_t seq;
    unsigned i;
    if (slot < 0 || slot >= SLOTS || len != 6 + FRAME / 2 || p[0] != P_VOICE || !s_open) return;
    seq = (uint16_t)(p[1] | p[2] << 8);
    if (s_seq_seen[slot] && (int16_t)(seq - s_seq_in[slot]) <= 0) return;      /* old or repeated */
    s_seq_in[slot] = seq;
    s_seq_seen[slot] = 1;
    st.pred = (int16_t)(p[3] | p[4] << 8);
    st.index = p[5] > 88 ? 88 : p[5];
    for (i = 0; i < FRAME / 2; i++) {
        pcm[2 * i] = (int16_t)adpcm_sample(&st, p[6 + i] & 15);
        pcm[2 * i + 1] = (int16_t)adpcm_sample(&st, p[6 + i] >> 4);
    }
    {   /* how much comes in, for the log (and the tests) */
        static unsigned got[SLOTS];
        if ((++got[slot] & (got[slot] - 1)) == 0 || got[slot] % 250 == 0)
            fprintf(stderr, "[VOICE] %u packet(s) from room slot %d (sequence %u)\n", got[slot], slot, seq);
    }
    s_heard[slot] = GetTickCount64();
    AcquireSRWLockExclusive(&s_lock);
    if (s_wr[slot] - s_rd[slot] + FRAME > MAX_BEHIND) s_rd[slot] = s_wr[slot] - KEEP;   /* a late burst: catch up */
    for (i = 0; i < FRAME; i++) s_ring[slot][(s_wr[slot] + i) % RING] = pcm[i];
    s_wr[slot] += FRAME;
    ReleaseSRWLockExclusive(&s_lock);
}

/* ---- sending -------------------------------------------------------------------------------- */

static void send_frame(const int16_t *pcm, uint16_t seq, Adpcm *st)
{
    uint8_t b[6 + FRAME / 2];
    int i;
    b[0] = P_VOICE;
    b[1] = (uint8_t)seq;
    b[2] = (uint8_t)(seq >> 8);
    b[3] = (uint8_t)st->pred;
    b[4] = (uint8_t)(st->pred >> 8);
    b[5] = (uint8_t)st->index;
    for (i = 0; i < FRAME / 2; i++) {
        int lo = adpcm_nibble(st, pcm[2 * i]), hi = adpcm_nibble(st, pcm[2 * i + 1]);
        b[6 + i] = (uint8_t)(lo | hi << 4);
    }
    netplay_send_voice(b, (int)sizeof(b));
}

/* Level before sending. Headset microphones record quietly ("my voice is too quiet", the first test
 * with a real microphone), so with voice_auto_level a frame is brought towards a common loudness,
 * up to 6x, the gain following slowly (quiet frames, breath and room noise, never raise it); then
 * the player's own voice_mic_volume. Every frame read sets the level meter the settings show. */
#define AGC_TARGET 4500.0f
#define AGC_MAX    6.0f
static volatile LONG s_meter;                   /* the microphone's level after the gain, 0..1000 */

static void level(int16_t *pcm, float *gain)
{
    double sum = 0, out = 0;
    float rms, want, g;
    int i;
    for (i = 0; i < FRAME; i++) sum += (double)pcm[i] * pcm[i];
    rms = (float)sqrt(sum / FRAME);
    if (!recomp_settings_get("online", "voice_auto_level", 1)) {
        *gain = 1.0f;
    } else if (rms > 250.0f) {
        want = AGC_TARGET / rms;
        if (want > AGC_MAX) want = AGC_MAX;
        if (want < 1.0f) want = 1.0f;
        *gain += (want - *gain) * (want < *gain ? 0.5f : 0.15f);   /* down fast, up slowly */
    }
    g = *gain * (float)recomp_settings_get("online", "voice_mic_volume", 100) / 100.0f;
    for (i = 0; i < FRAME; i++) {
        float v = pcm[i] * g;
        pcm[i] = (int16_t)(v > 32767.0f ? 32767 : v < -32768.0f ? -32768 : v);
        out += (double)pcm[i] * pcm[i];
    }
    out = sqrt(out / FRAME) / 12000.0;          /* a loud voice fills most of the meter */
    InterlockedExchange(&s_meter, (LONG)(out > 1.0 ? 1000 : out * 1000));
}

float voice_mic_meter(void) { return s_in ? (float)s_meter / 1000.0f : -1.0f; }

int voice_player_volume(int slot) { return slot >= 0 && slot < SLOTS ? slot_percent(slot) : 100; }

void voice_set_player_volume(int slot, int percent)
{
    char name[25];
    unsigned account;
    if (slot < 0 || slot >= SLOTS || !slot_who(slot, name, sizeof(name), &account)) return;
    vmute_set(name, account, percent);      /* by the player, kept for the session */
    s_slot_pct[slot] = slot_percent(slot);
    fprintf(stderr, "[VOICE] %s (slot %d%s): %d %%%s\n", name, slot, account ? ", account known" : "", vmute_percent(name, account),
            vmute_percent(name, account) ? "" : " (muted)");
}

int voice_player_social_muted(int slot)
{
    char name[25];
    unsigned account;
    return slot >= 0 && slot < SLOTS && slot_who(slot, name, sizeof(name), &account) && social_player_muted(name, account);
}

static DWORD WINAPI voice_thread(LPVOID unused)
{
    int16_t pcm[FRAME];
    uint16_t seq = 0;
    Adpcm enc = { 0, 0 };
    int hang = 0, test = getenv("RECOMP_VOICE_TEST_TONE") != NULL;
    float agc = 1.0f;
    double phase = 0;
    ULONGLONG next_tone = 0;
    (void)unused;
    {   /* named for crash reports (main.c prints the thread's name) */
#if defined(_WIN32)
        typedef HRESULT (WINAPI *SetThreadDescriptionFn)(HANDLE, PCWSTR);
        SetThreadDescriptionFn name = (SetThreadDescriptionFn)(void *)GetProcAddress(GetModuleHandleW(L"kernel32.dll"),
                                                                                    "SetThreadDescription");
        if (name) name(GetCurrentThread(), L"voice chat");
#else
        host_thread_name("voice chat");
#endif
    }
    for (;;) {
        int mode = recomp_settings_get("online", "voice", 1);     /* 0 off, 1 push to talk, 2 open */
        int want = mode != 0 && netplay_voice_room();
        char keyname[32];
        int vk, i, got;
        Sleep(10);
        if (!want) {
            if (s_open || s_in) close_all();
            continue;
        }
        if (s_open && s_stereo != rts_social_voice_stereo()) {     /* into or out of a Run the Streets room */
            close_all();                                            /* the mutes are the session's: they stay */
            continue;
        }
        if (!s_open && !open_playback()) continue;
        {   /* tests: RECOMP_TEST_VOICE_MUTE=SECONDS:SLOT:PERCENT, once the slot has a player, that long after the voice came up
             * (the VOICE CHAT page's own call); a chat window's MUTE IN ROOM is RECOMP_TEST_SOCIAL_UI's mute=NAME */
            static ULONGLONG up_at;
            static int done;
            const char *e = getenv("RECOMP_TEST_VOICE_MUTE");
            if (!up_at) up_at = GetTickCount64();
            if (e && !done && GetTickCount64() - up_at >= (ULONGLONG)(atof(e) * 1000.0)) {
                const char *c = strchr(e, ':');
                const char *d = c ? strchr(c + 1, ':') : NULL;
                int slot = c ? atoi(c + 1) : -1, pct = d ? atoi(d + 1) : 0;
                char who[25];
                if (c && netplay_room_name(slot, who, sizeof(who))) {
                    voice_set_player_volume(slot, pct);
                    done = voice_player_volume(slot) == pct;
                }
            }
        }
        {   /* tests: RECOMP_TEST_VOICE_MUTE_NAME=SECONDS:NAME, what the chat window's MUTE IN ROOM does (voice_mute.h, by account
             * once the player has written a line, else by name), once the player's account is known; the chat window itself only
             * comes up between a quick match's fights, so the scenario cannot press it in the room */
            static ULONGLONG up_at;
            static int done;
            const char *e = getenv("RECOMP_TEST_VOICE_MUTE_NAME");
            if (!up_at) up_at = GetTickCount64();
            if (e && !done && GetTickCount64() - up_at >= (ULONGLONG)(atof(e) * 1000.0) && strchr(e, ':')) {
                const char *want = strchr(e, ':') + 1;
                int k;
                for (k = 0; k < SLOTS; k++) {
                    char who[25];
                    unsigned account;
                    if (!netplay_room_name(k, who, sizeof(who)) || strcmp(who, want)) continue;
                    account = netplay_room_account(k);
                    if (!account) break;        /* their first line is not in yet: the account comes with it */
                    vmute_mute(who, account, 1);
                    fprintf(stderr, "[VOICE] test: %s muted by account %u (slot %d)\n", who, account, k);
                    done = 1;
                    break;
                }
            }
        }
        feed_speakers();
        if (netplay_listen_only()) {    /* spectator mode: it hears the room, it never talks (a hill's watchers do) */
            if (s_in) close_mic();
            InterlockedExchange(&s_sending, 0);
            continue;
        }

        if (test) {                     /* a 440 Hz tone, 40 ms at a time, as if someone talked all along */
            ULONGLONG now = GetTickCount64();
            if (now < next_tone) continue;
            next_tone = next_tone ? next_tone + 40 : now + 40;
            for (i = 0; i < FRAME; i++) { pcm[i] = (int16_t)(6000 * sin(phase)); phase += 2 * 3.14159265 * 440 / RATE; }
            InterlockedExchange(&s_sending, 1);
            send_frame(pcm, ++seq, &enc);
            continue;
        }
        recomp_settings_get_text("online", "voice_key", keyname, sizeof(keyname), "T");
        vk = key_code(keyname);
        /* The chat's text box has the keyboard (social.h): a letter, digit or space bound to
         * push-to-talk types there and does not talk. Other keys and the pad button still talk. */
        if (social_typing() && ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9') || vk == VK_SPACE)) vk = 0;
        if (mode == 1 && !s_in && (key_held(vk) || pad_held())) open_mic();   /* the microphone opens at the first press */
        if (mode == 2) open_mic();
        if (!s_in) { InterlockedExchange(&s_sending, 0); continue; }
        while ((got = read_mic(pcm)) != 0) {
            int send;
            if (got < 0) continue;
            if (mode == 1) {
                send = key_held(vk) || pad_held();
            } else {                    /* open: send while the voice is above the room noise, and a moment after */
                double sum = 0;
                for (i = 0; i < FRAME; i++) sum += (double)pcm[i] * pcm[i];
                if (sqrt(sum / FRAME) > 400.0) hang = OPEN_HANG;     /* before the level control: quiet microphones too */
                send = hang > 0;
                if (hang > 0) hang--;
            }
            level(pcm, &agc);           /* every frame: the meter shows what would go out */
            if (send) {
                if (!s_sending) enc.pred = 0, enc.index = 0;    /* a fresh start for each burst */
                send_frame(pcm, ++seq, &enc);
            }
            InterlockedExchange(&s_sending, send);
        }
    }
}

static BOOL CALLBACK start_once(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
    HANDLE t = CreateThread(NULL, 0, voice_thread, NULL, 0, NULL);
    (void)once; (void)param; (void)ctx;
    if (t) CloseHandle(t);
    return TRUE;
}

int voice_mic_blocked(char *out, int size)
{
    if (!s_mic_blocked) return 0;
    snprintf(out, (size_t)size, "macOS blocks the microphone. Allow FFNY Online in System Settings > Privacy & Security > "
                                "Microphone, then start the game again.");
    return 1;
}

int voice_talking(int slot)
{
    if (slot < 0 || slot >= SLOTS || !s_open || !s_heard[slot] || !s_slot_pct[slot]) return 0;
    return GetTickCount64() - s_heard[slot] <= TALK_MS;
}

int voice_sending(void) { return s_open && s_sending; }

int voice_overlay(char *out, int size)
{
    ULONGLONG now = GetTickCount64();
    int i, n = 0, used = 0;
    InitOnceExecuteOnce(&s_once, start_once, NULL, NULL);
    if (!s_open || size <= 0) return 0;
    out[0] = 0;
    if (s_sending) used += snprintf(out + used, (size_t)(size - used), "MIC ON");
    for (i = 0; i < SLOTS && used < size - 1; i++) {
        char name[25];
        if (!s_heard[i] || now - s_heard[i] > TALK_MS || !s_slot_pct[i]) continue;     /* a muted player is not listed */
        if (!netplay_room_name(i, name, sizeof(name))) snprintf(name, sizeof(name), "Player %d", i + 1);
        used += snprintf(out + used, (size_t)(size - used), "%s%s", used ? (n ? ", " : "   Talking: ") : "Talking: ", name);
        n++;
    }
    return used > 0;
}

#else

void voice_on_packet(int slot, const uint8_t *p, int len) { (void)slot; (void)p; (void)len; }
int voice_overlay(char *out, int size) { (void)out; (void)size; return 0; }
float voice_mic_meter(void) { return -1.0f; }
int voice_player_volume(int slot) { (void)slot; return 100; }
int voice_player_social_muted(int slot) { (void)slot; return 0; }
void voice_set_player_volume(int slot, int percent) { (void)slot; (void)percent; }
int voice_mic_blocked(char *out, int size) { (void)out; (void)size; return 0; }
int voice_talking(int slot) { (void)slot; return 0; }
int voice_sending(void) { return 0; }

#endif

int voice_no_keyboard(void)
{
#if defined(_WIN32) || !DEFJAM_ONLINE_POSIX
    return 0;
#else
    /* a Deck names keyboards of its own (its buttons, Steam's controller), so Gaming Mode is asked first */
    const char *desktop = getenv("XDG_CURRENT_DESKTOP");
    return getenv("GAMESCOPE_WAYLAND_DISPLAY") != NULL || (desktop && strstr(desktop, "gamescope")) || !SDL_HasKeyboard();
#endif
}

int voice_pad_button(void)
{
    int which = recomp_settings_get("online", "voice_pad", VOICE_PAD_AUTO);
    if (which != VOICE_PAD_AUTO) return which;
    return voice_no_keyboard() ? VOICE_PAD_RIGHT_STICK : VOICE_PAD_OFF;
}
