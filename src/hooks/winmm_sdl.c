/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* waveOut/waveIn on SDL3 audio (winmm_sdl.h). Not built on Windows. */
#if !defined(_WIN32) && DEFJAM_ONLINE_POSIX
#include "winmm_sdl.h"
#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define QMAX 16

typedef struct {
    SDL_AudioStream *stream;
    SDL_Mutex *lock;
    WAVEHDR *q[QMAX];       /* written (out) or added (in), in order */
    int head, count;
    DWORD pos;              /* bytes of q[head] played (out) or filled (in) */
    int recording;
} Dev;

static void set_done(WAVEHDR *h) { __atomic_or_fetch(&h->dwFlags, WHDR_DONE, __ATOMIC_SEQ_CST); }

/* SDL wants `additional` more bytes for the speakers: the written headers, in order, then silence. */
static void SDLCALL out_cb(void *user, SDL_AudioStream *stream, int additional, int total)
{
    Dev *d = (Dev *)user;
    (void)total;
    SDL_LockMutex(d->lock);
    while (additional > 0 && d->count > 0) {
        WAVEHDR *h = d->q[d->head];
        DWORD left = h->dwBufferLength - d->pos, take = (DWORD)additional < left ? (DWORD)additional : left;
        SDL_PutAudioStreamData(stream, h->lpData + d->pos, (int)take);
        d->pos += take;
        additional -= (int)take;
        if (d->pos >= h->dwBufferLength) {
            set_done(h);
            d->head = (d->head + 1) % QMAX;
            d->count--;
            d->pos = 0;
        }
    }
    SDL_UnlockMutex(d->lock);
    if (additional > 0) {           /* nothing queued: silence, as winmm plays nothing */
        static const char zero[1024];
        while (additional > 0) {
            int n = additional < (int)sizeof(zero) ? additional : (int)sizeof(zero);
            SDL_PutAudioStreamData(stream, zero, n);
            additional -= n;
        }
    }
}

/* the microphone has `additional` new bytes: into the added headers, in order */
static void SDLCALL in_cb(void *user, SDL_AudioStream *stream, int additional, int total)
{
    Dev *d = (Dev *)user;
    (void)additional; (void)total;
    SDL_LockMutex(d->lock);
    for (;;) {
        WAVEHDR *h;
        int got;
        if (d->count == 0) {        /* no buffer: what the microphone says is lost, as with winmm */
            char drop[1024];
            if (SDL_GetAudioStreamData(stream, drop, sizeof(drop)) <= 0) break;
            continue;
        }
        h = d->q[d->head];
        got = SDL_GetAudioStreamData(stream, h->lpData + d->pos, (int)(h->dwBufferLength - d->pos));
        if (got <= 0) break;
        d->pos += (DWORD)got;
        if (d->pos >= h->dwBufferLength) {
            h->dwBytesRecorded = d->pos;
            set_done(h);
            d->head = (d->head + 1) % QMAX;
            d->count--;
            d->pos = 0;
        }
    }
    SDL_UnlockMutex(d->lock);
}

static Dev *open_dev(const WAVEFORMATEX *f, int recording)
{
    SDL_AudioSpec spec;
    Dev *d;
    if (!f || f->wFormatTag != WAVE_FORMAT_PCM || f->wBitsPerSample != 16) return NULL;
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) return NULL;
    d = (Dev *)calloc(1, sizeof(*d));
    if (!d) return NULL;
    d->recording = recording;
    d->lock = SDL_CreateMutex();
    spec.format = SDL_AUDIO_S16LE;
    spec.channels = f->nChannels;
    spec.freq = (int)f->nSamplesPerSec;
    d->stream = SDL_OpenAudioDeviceStream(recording ? SDL_AUDIO_DEVICE_DEFAULT_RECORDING : SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK,
                                          &spec, recording ? in_cb : out_cb, d);
    if (!d->stream || !d->lock) {
        fprintf(stderr, "[VOICE] SDL audio %s: %s\n", recording ? "recording" : "playback", SDL_GetError());
        if (d->lock) SDL_DestroyMutex(d->lock);
        free(d);
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        return NULL;
    }
    return d;
}

static void close_dev(Dev *d)
{
    if (!d) return;
    SDL_DestroyAudioStream(d->stream);      /* stops the callbacks first */
    SDL_DestroyMutex(d->lock);
    free(d);
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
}

static MMRESULT queue(Dev *d, WAVEHDR *h)
{
    MMRESULT r = MMSYSERR_NOERROR;
    if (!d || !h) return MMSYSERR_INVALPARAM;
    __atomic_and_fetch(&h->dwFlags, ~(DWORD)WHDR_DONE, __ATOMIC_SEQ_CST);
    SDL_LockMutex(d->lock);
    if (d->count < QMAX) d->q[(d->head + d->count++) % QMAX] = h;
    else r = MMSYSERR_INVALPARAM;
    SDL_UnlockMutex(d->lock);
    return r;
}

/* every queued header back to the caller, done */
static void flush(Dev *d)
{
    if (!d) return;
    SDL_LockMutex(d->lock);
    while (d->count > 0) {
        set_done(d->q[d->head]);
        d->head = (d->head + 1) % QMAX;
        d->count--;
    }
    d->pos = 0;
    SDL_UnlockMutex(d->lock);
    SDL_ClearAudioStream(d->stream);
}

MMRESULT wsdl_out_open(HWAVEOUT *h, UINT id, const WAVEFORMATEX *f, DWORD_PTR cb, DWORD_PTR inst, DWORD flags)
{
    Dev *d;
    (void)id; (void)cb; (void)inst; (void)flags;
    d = open_dev(f, 0);
    *h = d;
    if (!d) return MMSYSERR_INVALPARAM;
    SDL_ResumeAudioStreamDevice(d->stream);
    return MMSYSERR_NOERROR;
}
MMRESULT wsdl_out_prepare(HWAVEOUT h, WAVEHDR *hdr, UINT size) { (void)h; (void)hdr; (void)size; return MMSYSERR_NOERROR; }
MMRESULT wsdl_out_unprepare(HWAVEOUT h, WAVEHDR *hdr, UINT size) { (void)h; (void)hdr; (void)size; return MMSYSERR_NOERROR; }
MMRESULT wsdl_out_write(HWAVEOUT h, WAVEHDR *hdr, UINT size) { (void)size; return queue((Dev *)h, hdr); }
MMRESULT wsdl_out_reset(HWAVEOUT h) { flush((Dev *)h); return MMSYSERR_NOERROR; }
MMRESULT wsdl_out_close(HWAVEOUT h) { close_dev((Dev *)h); return MMSYSERR_NOERROR; }

MMRESULT wsdl_in_open(HWAVEIN *h, UINT id, const WAVEFORMATEX *f, DWORD_PTR cb, DWORD_PTR inst, DWORD flags)
{
    (void)id; (void)cb; (void)inst; (void)flags;
    *h = open_dev(f, 1);
    return *h ? MMSYSERR_NOERROR : MMSYSERR_INVALPARAM;
}
MMRESULT wsdl_in_prepare(HWAVEIN h, WAVEHDR *hdr, UINT size) { (void)h; (void)size; hdr->dwBytesRecorded = 0; return MMSYSERR_NOERROR; }
MMRESULT wsdl_in_unprepare(HWAVEIN h, WAVEHDR *hdr, UINT size) { (void)h; (void)hdr; (void)size; return MMSYSERR_NOERROR; }
MMRESULT wsdl_in_add(HWAVEIN h, WAVEHDR *hdr, UINT size) { (void)size; hdr->dwBytesRecorded = 0; return queue((Dev *)h, hdr); }
MMRESULT wsdl_in_start(HWAVEIN h) { Dev *d = (Dev *)h; if (!d) return MMSYSERR_INVALPARAM; SDL_ResumeAudioStreamDevice(d->stream); return MMSYSERR_NOERROR; }
MMRESULT wsdl_in_reset(HWAVEIN h) { Dev *d = (Dev *)h; if (d) SDL_PauseAudioStreamDevice(d->stream); flush(d); return MMSYSERR_NOERROR; }
MMRESULT wsdl_in_close(HWAVEIN h) { close_dev((Dev *)h); return MMSYSERR_NOERROR; }

#endif
