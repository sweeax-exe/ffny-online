#ifndef DEFJAM_FRAME_START_H
#define DEFJAM_FRAME_START_H
#include <stdint.h>

/* When a fight's frame starts, which is when its step reads the controllers: frame_start.c. */

/* [display] low_latency: whether the port shortens the way from the controller to the picture. */
int low_latency_on(void);

void frame_start_swap(uint32_t fence);      /* the game's thread: Direct3D's last fence of a frame */
void frame_start_gate(void);                /* the game's thread: before the frame's first step check */
void frame_start_stepped(void);             /* the game's thread: at its later checks, behind a step */
/* Frames since the start, for the fight's pacing (netplay.c): in all, without a game update, with two or more. */
typedef struct { unsigned all, still, jump; } frame_counts;
extern frame_counts g_frame_counts;
/* The executor's thread, after a present: how long the finished frame had waited for it, whether the
 * GPU had finished drawing it (d3d8_present_frame_drawn), and whether the present waited for the
 * display (d3d8_present_display_paced) instead of the executor's timer. */
void frame_start_presented(uint64_t spare_ns, int drawn, int display_paced);

/* The rule, on its own for the tests. Times are in nanoseconds. */
#define FRAME_START_SEEN 64
typedef struct {
    int64_t hold;           /* how long the next frame's start may be held for the previous picture */
    int64_t past;           /* and how long after it */
    int64_t room[FRAME_START_SEEN];     /* what the last frames had to spare, and how much of it they were held */
    unsigned seen;
    unsigned rest;          /* frames left before it may grow again */
    unsigned backoff;       /* how long the next rest is */
    uint64_t shorts;        /* which of the last 64 frames were short of time, a bit each */
    unsigned calm;          /* frames since the last shortage */
} frame_start_rule;
/* Whether the hold is why a frame had too little to spare: without it, the step would have been done while
 * the game waited for the previous picture anyway, so `step_ns` is all the hold can take from a frame. */
int frame_start_short(int64_t spare, int drawn, int display_paced, int64_t step_ns, int64_t past);
/* The next frame's hold: `short_of_time` when the hold left the last frame too little to spare,
 * `waited` is what this frame was held for the picture and `shown` whether that came out, `spare` is
 * what the latest present's frame had to spare when the display paced it, else negative. */
void frame_start_next(frame_start_rule *r, int short_of_time, int64_t waited, int shown, int64_t spare);
#endif
