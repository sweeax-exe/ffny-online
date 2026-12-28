/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 sweeax-exe (FFNY Online) */
/* Voice chat in online rooms: everyone in the room hears everyone, in the room and in the fight.
 * Through the relay as DATA (netplay.c forwards P_VOICE packets here), 16 kHz mono IMA ADPCM,
 * 40 ms a packet, only while a player talks. Push-to-talk (a key), open microphone with voice
 * detection, or off: the "online" settings voice, voice_key, voice_volume. voice_pad. */
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define P_VOICE 7           /* netplay DATA payload type: u16 sequence, i16 predictor, u8 index, 320 bytes */

/* A voice packet from the room member in relay slot `slot` (the netplay thread). */
void voice_on_packet(int slot, const uint8_t *p, int len);

/* A line for the screen: who is talking, and whether this PC sends; 0 when there is nothing to show. */
int voice_overlay(char *out, int size);

/* The microphone's level after the gains, 0..1, for the settings' meter; -1 while it is closed. */
float voice_mic_meter(void);

/* 1 when the system keeps the microphone from the game (macOS: the player said no when it asked): the sentence that
 * says where to allow it is in `out`. */
int voice_mic_blocked(char *out, int size);

/* One room member's volume in percent (0 mutes them, up to 200), by relay slot. The slot only says who: the setting
 * belongs to that player (their account, else their name) for the whole game session, in any room, and the chat
 * window's MUTE IN ROOM sets the same thing (voice_mute.h). 0 also when this account muted or blocked them in the
 * social features (voice_player_social_muted tells those apart). */
int voice_player_volume(int slot);
void voice_set_player_volume(int slot, int percent);
int voice_player_social_muted(int slot);

/* Run the Streets' speaker icons (rts_social_ui.inc): room slot `slot` was heard in the last 300 ms; this PC sends. */
int voice_talking(int slot);
int voice_sending(void);

/* online.voice_pad's values, in the setting's order. AUTO is the default. */
enum { VOICE_PAD_OFF, VOICE_PAD_BACK, VOICE_PAD_LEFT_STICK, VOICE_PAD_RIGHT_STICK, VOICE_PAD_DPAD_UP, VOICE_PAD_DPAD_DOWN,
       VOICE_PAD_AUTO };
/* The controller's push-to-talk button now, never AUTO. AUTO is the right stick's click where nobody has a key to hold
 * (Steam's Gaming Mode, or no keyboard connected), else off; on Windows always off. The right stick's click because the
 * fights do not read it, and in a room BACK opens the chat and the left stick's click the quick chat. */
int voice_pad_button(void);
/* Nobody has a keyboard here: Steam's Gaming Mode, or none is connected. Always 0 on Windows. */
int voice_no_keyboard(void);

#ifdef __cplusplus
}
#endif
