"""When a fight's frame starts: the hold grows evenly, never eats the time a PC needs, and only holds in a fight."""
from pathlib import Path
import os
import shutil
import subprocess
import pytest

ROOT = Path(__file__).resolve().parents[2]
DRIVER = r'''
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
unsigned char memory[0x400000];
#include "frame_start.c"
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x);exit(1); } } while(0)
static int setting=1;
int recomp_settings_get(const char *s,const char *k,int d) { (void)s;(void)k;(void)d;return setting; }
uint64_t xbox_HostNowNs(void)
{ LARGE_INTEGER c,f;QueryPerformanceCounter(&c);QueryPerformanceFrequency(&f);return (uint64_t)((double)c.QuadPart*1e9/f.QuadPart); }
int input_latency_on(void) { return 0; }
void xbox_InputTraceEmit(const char *s,int p,const void *d,unsigned n,uint64_t a,uint64_t b) {}
#define FENCE 0x19000u
static DWORD WINAPI executor(void *ms)
{ uint64_t t=xbox_HostNowNs();while(xbox_HostNowNs()-t<(size_t)ms*1000000u) SwitchToThread();frame_start_presented(9*MS,1,0);MEM32(FENCE)+=2;return 0; }
static double gate_ms(void)
{ uint64_t t=xbox_HostNowNs();frame_start_gate();return (double)(xbox_HostNowNs()-t)/1e6; }
/* The title's step gate (src/recomp_manual.c): a queue of ticks, popped one a step, up to four a frame. */
static uint32_t g_ecx,g_eax,g_esp;
static int tick_in_step;                /* a tick that comes while the step runs */
static int entry_late,given;            /* the other player's entry for the next step is still on its way */
int netplay_step_would_wait(void) { return entry_late; }
void defjam_frame_clock_give_back(void) { given++; }
static void step_gate_check(void) {}
void sub_000D75E0_gen(void)
{
    uint32_t q=g_ecx;g_esp+=4;
    if(!MEM32(q+0x17CC)) { MEM32(q+0x1A5C)=0;g_eax=0;return; }
    MEM32(q+0x17CC)--;
    if(++MEM32(q+0x1A5C)<5) { g_eax=0x101;return; }
    MEM32(q+0x1A5C)=0;g_eax=0x100;
}
static int ig_begun,ig_done;    /* integrity.c watches between a frame's last step and the next frame's first check */
void integrity_frame_begin(void){ig_begun++;}
void integrity_frame_done(void){ig_done++;}
#include "step_gate.inc"
static unsigned a_frame(unsigned ticks)
{
    unsigned steps=0;
    g_ecx=0x20000;g_esp=0x30000;MEM32(0x20000+0x17CC)+=ticks;
    for(;;) { uint32_t sp=g_esp;sub_000D75E0();CHECK(g_esp==sp+4);if(!(g_eax&0xFF)) break;steps++;if(tick_in_step-->0) MEM32(0x20000+0x17CC)++; }
    CHECK(MEM32(0x20000+0x1A5C)==0);tick_in_step=0;return steps;
}
int main(void)
{
    frame_start_rule r={0};
    int64_t before;
    unsigned i;
    /* Even growth: never more than the steered clock tick can follow (1% of a 60 Hz period). */
    for(i=0;i<400;i++) { before=r.hold;frame_start_next(&r,0,r.hold,0,-1);CHECK(r.hold-before<=160000 && r.hold<=HOLD_MOST); }
    CHECK(r.hold==HOLD_MOST && r.past==0);      /* the executor's timer paces: never past the picture */
    /* Single hitches change nothing. */
    for(i=0;i<300;i++) frame_start_next(&r,i%40==0,12*MS,1,-1);
    CHECK(r.hold==HOLD_MOST);
    for(i=0;i<70;i++) frame_start_next(&r,0,12*MS,1,-1);
    /* Short of time again and again: a cut under half a frame from what was really spent, then a rest. */
    for(i=0;i<3;i++) frame_start_next(&r,1,12*MS,1,-1);
    CHECK(r.hold==7*MS);
    for(i=0;i<2;i++) frame_start_next(&r,1,7*MS,0,-1);
    CHECK(r.hold==7*MS);
    for(i=0;i<110;i++) frame_start_next(&r,0,7*MS,0,-1);
    CHECK(r.hold==7*MS);
    for(i=0;i<30;i++) frame_start_next(&r,0,r.hold,0,-1);
    CHECK(r.hold>7*MS && r.hold<12*MS);
    /* A PC that is always short: no hold, and tries ever more rarely. */
    for(i=0;i<20000;i++) frame_start_next(&r,r.hold>0,r.hold,0,-1);
    { unsigned tries=0;for(i=0;i<18000;i++) { frame_start_next(&r,r.hold>0,r.hold,0,-1);tries+=r.hold>0; } CHECK(tries<=60); }
    CHECK(r.backoff==REST_MOST);
    for(i=0;i<2*CALM;i++) frame_start_next(&r,0,r.hold,0,-1);
    CHECK(r.backoff==REST_FIRST);
    /* The display paces: on past the picture, evenly, until a frame is done just before it can be queued.
     * Frames take 3 ms here, every 20th 2 ms more; the rest of 16.7 ms is spare. */
    for(i=0;i<1200;i++) {
        int64_t spare=16700000-3*MS-(i%20==0)*2*MS-r.past;
        before=r.past;frame_start_next(&r,spare<PACED_LEAST,11*MS,1,spare);
        CHECK(r.past-before<=160000 && before-r.past<=160000);
    }
    CHECK(r.past>7*MS && r.past<8*MS);
    for(i=0;i<600;i++) {        /* a hitch a second: it stays */
        int64_t spare=i%60==0?0:16700000-3*MS-(i%20==0)*2*MS-r.past;
        frame_start_next(&r,spare<PACED_LEAST,11*MS,1,spare);CHECK(r.past>7*MS && r.past<9*MS);
    }
    for(i=0;i<3;i++) frame_start_next(&r,1,11*MS,1,0);
    CHECK(r.past<4*MS && r.hold==HOLD_MOST);      /* three came late: the part past the picture goes first */
    for(i=0;i<4000;i++) frame_start_next(&r,0,11*MS,1,16700000-12*MS-r.past);      /* heavier frames: it gives way */
    CHECK(r.past<2*MS);
    for(i=0;i<400;i++) frame_start_next(&r,0,11*MS,1,-1);       /* vsync turned off */
    CHECK(r.past==0);

    /* Only what the hold itself takes counts: the step's time, or, past the picture, all of it. */
    CHECK(!frame_start_short(9*MS,1,0,8*MS,0) && frame_start_short(MS,1,0,5*MS,0));
    CHECK(!frame_start_short(MS/2,1,0,MS,0) && !frame_start_short(0,1,0,MS/2,0));     /* short without it too */
    CHECK(frame_start_short(9*MS,0,0,2*MS,0) && !frame_start_short(9*MS,0,0,MS/2,0));
    CHECK(frame_start_short(MS/4,1,1,0,MS) && !frame_start_short(MS/4,1,1,9*MS,0) && !frame_start_short(MS,1,1,0,MS));

    /* The gate itself. */
    MEM32(0x234768)=0x10000;MEM32(0x10000+0x30)=FENCE;
    MEM32(0x3B8F30)=1;
    frame_start_gate();CHECK(s_on==1);
    /* The frames counted for the pacing: one step each is even; none is a late picture, two are a jump. */
    { static const unsigned steps[]={1,1,0,2,1,0,4};unsigned k,u;
      frame_counts was;frame_start_stepped();frame_start_gate();was=g_frame_counts;
      for(k=0;k<7;k++) { for(u=0;u<steps[k];u++) frame_start_stepped();frame_start_gate(); }
      CHECK(g_frame_counts.all-was.all==7 && g_frame_counts.still-was.still==2 && g_frame_counts.jump-was.jump==2); }
    /* One frame runs what was queued at its start: a tick during its step is the next frame's. */
    CHECK(a_frame(0)==0 && a_frame(1)==1);
    for(i=0;i<5;i++) { tick_in_step=1;CHECK(a_frame(i==0)==1); }    /* ends behind the tick every time: one a frame */
    CHECK(a_frame(0)==1 && a_frame(0)==0);
    tick_in_step=1;CHECK(a_frame(3)==3 && a_frame(0)==1);           /* a backlog is caught up on */
    CHECK(a_frame(6)==4 && a_frame(0)==1);                          /* the title drops a fifth */
    /* Online, ahead of the other player: no second step that would wait, a tick given back instead. */
    entry_late=1;CHECK(a_frame(2)==1 && given==1 && a_frame(0)==1 && given==1);entry_late=0;CHECK(a_frame(2)==2 && given==1);
    MEM32(0x3B8F30)=2;tick_in_step=1;CHECK(a_frame(1)==2);MEM32(0x3B8F30)=1;    /* outside a fight as the title does it */
    CHECK(ig_begun==ig_done && ig_begun>10);    /* every frame opens and closes the watch once */
    MEM32(FENCE)=100;frame_start_swap(102);
    for(i=0;i<60;i++) frame_start_gate();       /* grows while nothing comes out, and always returns */
    { double ms=gate_ms();CHECK(ms>6 && ms<13); }
    for(i=0;i<130;i++) frame_start_gate();
    { HANDLE t=CreateThread(NULL,0,executor,(void *)5,0,NULL);double ms=gate_ms();
      CHECK(ms>3 && ms<13 && picture_out());WaitForSingleObject(t,INFINITE);CloseHandle(t); }
    CHECK(gate_ms()<1);                         /* the picture is out already */
    MEM32(0x3B8F30)=2;frame_start_swap(200);CHECK(gate_ms()<1);     /* decided: no hold, and it starts over */
    MEM32(0x3B8F30)=1;CHECK(gate_ms()<1);
    frame_start_presented(9*MS,0,1);CHECK(s_last==9*MS*4+1);
    { uint64_t t=xbox_HostNowNs();while(xbox_HostNowNs()-t<2*MS) YieldProcessor(); }
    frame_start_stepped();CHECK(s_step>=2*MS && s_step<20*MS);
    s_on=-1;setting=0;frame_start_gate();CHECK(s_on==1);    /* the setting is read once */
    s_on=-1;_putenv("RECOMP_FRAME_START=0");frame_start_gate();CHECK(s_on==0 && gate_ms()<1);
    puts("frame start checks passed");return 0;
}
'''
TYPES = '''#include <stdint.h>
extern unsigned char memory[];
#define MEM32(a) (*(uint32_t *)(memory+(a)))
'''

def test_the_hold_is_even_and_leaves_a_slow_pc_its_time(tmp_path):
    cl = shutil.which('cl')
    if not cl: pytest.skip('native MSVC fixture')
    inc = tmp_path / 'recomp/gen'; inc.mkdir(parents=True)
    (tmp_path / 'host.h').write_text('#include <windows.h>\n#include <stdint.h>\n')
    (inc / 'recomp_types.h').write_text(TYPES)
    manual = (ROOT / 'src/recomp_manual.c').read_text(encoding='utf-8')
    begin = manual.index('extern void sub_000D75E0_gen(void);')
    (tmp_path / 'step_gate.inc').write_text(manual[begin:manual.index('/* The shift for a frame-clock tick', begin)])
    driver = tmp_path / 'driver.c'; driver.write_text(DRIVER)
    exe = tmp_path / 'start.exe'
    result = subprocess.run([cl, '/nologo', '/O2', '/TC', '/I' + str(tmp_path), '/I' + str(ROOT / 'src/hooks'), str(driver),
                             '/Fe:' + str(exe)], cwd=tmp_path, capture_output=True, text=True)
    assert result.returncode == 0, result.stdout + result.stderr
    env = {k: v for k, v in os.environ.items() if k != 'RECOMP_FRAME_START'}
    result = subprocess.run([str(exe)], env=env, capture_output=True, text=True)
    assert result.returncode == 0, result.stdout + result.stderr
