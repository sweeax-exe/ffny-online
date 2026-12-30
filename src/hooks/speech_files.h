/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* A speech file that is not there (speech_files.c, docs/research/missing-speech-files.md). */
#ifndef DEFJAM_SPEECH_FILES_H
#define DEFJAM_SPEECH_FILES_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Whether the n bytes at p hold a whole speech stream, as the player's walk needs it: blocks of a four-letter tag and a
 * length (little-endian, the eight bytes of tag and length included), "SCHl" first, up to the end block "SCEl" within n. */
int speech_stream_whole(const uint8_t *p, size_t n);

/* Whether voice is a number the speech archive can have files for (000..099, 500..599), or -1, no voice at all. */
int speech_voice_plausible(int voice);

/* recomp_manual.c: in place of the finished-load callback sub_0001AA10, and before sub_0001D1F0 plays a stream: 0 when
 * it must not (nothing whole at ptr). */
void speech_load_done(void);
int speech_may_play(uint32_t ptr);

#ifdef __cplusplus
}
#endif

#endif
