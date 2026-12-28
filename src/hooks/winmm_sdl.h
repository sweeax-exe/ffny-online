/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* winmm_sdl.h -- the waveOut/waveIn calls of the voice chat (voice.c) on SDL3 audio, off Windows.
 *
 * Windows keeps winmm. Elsewhere the runtime's win32_compat.h has waveOut stubs that always fail;
 * after including host.h, this header renames the calls voice.c makes to an implementation on
 * SDL3 audio streams with winmm's buffer semantics: a header handed to waveOutWrite is played in
 * order and gets WHDR_DONE once SDL has taken all of it; a header given to waveInAddBuffer is
 * filled in order from the microphone and gets WHDR_DONE and dwBytesRecorded when full. The flag
 * is set from SDL's audio thread, as winmm sets it from its own. */
#ifndef DEFJAM_WINMM_SDL_H
#define DEFJAM_WINMM_SDL_H

#if !defined(_WIN32)

#include "host.h"

typedef void *HWAVEIN;

MMRESULT wsdl_out_open(HWAVEOUT *h, UINT id, const WAVEFORMATEX *f, DWORD_PTR cb, DWORD_PTR inst, DWORD flags);
MMRESULT wsdl_out_prepare(HWAVEOUT h, WAVEHDR *hdr, UINT size);
MMRESULT wsdl_out_unprepare(HWAVEOUT h, WAVEHDR *hdr, UINT size);
MMRESULT wsdl_out_write(HWAVEOUT h, WAVEHDR *hdr, UINT size);
MMRESULT wsdl_out_reset(HWAVEOUT h);
MMRESULT wsdl_out_close(HWAVEOUT h);
MMRESULT wsdl_in_open(HWAVEIN *h, UINT id, const WAVEFORMATEX *f, DWORD_PTR cb, DWORD_PTR inst, DWORD flags);
MMRESULT wsdl_in_prepare(HWAVEIN h, WAVEHDR *hdr, UINT size);
MMRESULT wsdl_in_unprepare(HWAVEIN h, WAVEHDR *hdr, UINT size);
MMRESULT wsdl_in_add(HWAVEIN h, WAVEHDR *hdr, UINT size);
MMRESULT wsdl_in_start(HWAVEIN h);
MMRESULT wsdl_in_reset(HWAVEIN h);
MMRESULT wsdl_in_close(HWAVEIN h);

#define waveOutOpen            wsdl_out_open
#define waveOutPrepareHeader   wsdl_out_prepare
#define waveOutUnprepareHeader wsdl_out_unprepare
#define waveOutWrite           wsdl_out_write
#define waveOutReset           wsdl_out_reset
#define waveOutClose           wsdl_out_close
#define waveInOpen             wsdl_in_open
#define waveInPrepareHeader    wsdl_in_prepare
#define waveInUnprepareHeader  wsdl_in_unprepare
#define waveInAddBuffer        wsdl_in_add
#define waveInStart            wsdl_in_start
#define waveInReset            wsdl_in_reset
#define waveInClose            wsdl_in_close

#endif /* !_WIN32 */
#endif /* DEFJAM_WINMM_SDL_H */
