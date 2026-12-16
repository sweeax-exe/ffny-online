#ifndef DEFJAM_INPUT_LATENCY_H
#define DEFJAM_INPUT_LATENCY_H
#include <stdint.h>
void input_latency_start(void);
int input_latency_on(void);
void input_latency_step(void);
void input_latency_present(int before);
void input_latency_swap(int where, uint32_t fence);
void input_latency_gate(void);
void input_latency_flip(uint64_t age_ns, uint32_t semaphore);
void input_latency_shown(unsigned queued, unsigned shown, long long qpc);
uint32_t input_latency_semaphore(void);     /* the last fence the executor released */
void input_latency_guest(int slot, const uint32_t words[12], int after);
void input_latency_xdk_begin(uint32_t handle);
void input_latency_pad_cache(uint32_t base, int after, uint32_t writer);
/* Read-only guest probes, implemented beside the calibrated fighter fields. */
void defjam_input_latency_actor(uint32_t actor, int after);
#endif
