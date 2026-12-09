/*
 * Render thread (the main thread: it owns the window, OpenGL and the event pump).
 *
 * Game frames arrive from the game thread as recorded GS streams (gs/stream.c). Each is
 * executed once (the real image) and then presented in step with the display: with
 * interpolation, every display refresh during the following game-frame period shows the
 * frame replayed at a pose between the previous and the new frame. The optimized scheduler
 * estimates the next refresh time; the normal scheduler uses time since frame arrival.
 */
#include "../ps2_platform.h"
#include "../gs/gs.h"
#include "../gs/stream.h"
#include "prof.h"
#include <SDL3/SDL.h>
#include <math.h>
#include <stdio.h>

uint64_t gs_frame_count(void);

extern SDL_Window* g_window;

static double display_hz(void)
{
    static double test_hz = -1;   /* RECVX_DISPLAY_HZ (test aid): the refresh rate to assume, e.g. 1000 with vsync off */
    if (test_hz < 0) test_hz = SDL_getenv("RECVX_DISPLAY_HZ") ? SDL_atof(SDL_getenv("RECVX_DISPLAY_HZ")) : 0;
    if (test_hz > 1) return test_hz;
    const SDL_DisplayMode* m = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(g_window));
    return m && m->refresh_rate > 1.0f ? m->refresh_rate : 60.0;
}

/* G-SYNC / FreeSync (g_config.vrr): the highest rate that stays inside the variable refresh
   range. Presenting at the display's own maximum leaves the monitor at that maximum (the OSD
   never moves) and, with vsync, lets the swap fall back to fixed-rate vsync and its queue; a few
   images per second under it (NVIDIA's advice: about 3 at 144 Hz, more on faster panels) keeps
   every present a variable-refresh one. */
static double vrr_ceiling(double hz)
{
    double margin = hz * 0.025;
    return hz - (margin < 3.0 ? 3.0 : margin);
}

/* images per second: the display's refresh, or the "Frame rate limit" below it (G-SYNC: below
   the VRR ceiling as well) */
static double present_hz(double hz, int vrr)
{
    static const int fps_limits[] = { 0, 30, 60, 90, 120, 144 };   /* settings.c names */
    int lim = g_config.fps_limit > 0 && g_config.fps_limit < 6 ? fps_limits[g_config.fps_limit] : 0;
    double rate = lim && lim < hz ? lim : hz;
    if (vrr) {
        double top = vrr_ceiling(hz);
        if (rate > top) rate = top;
    }
    return rate;
}

/* log the rates once per change, so a G-SYNC report can say what the game asked for */
static void vrr_log(int vrr, double hz, double rate)
{
    static int last_vrr = -1;
    static double last_hz = -1, last_rate = -1;
    if (last_vrr == vrr && last_hz == hz && last_rate == rate) return;
    last_vrr = vrr; last_hz = hz; last_rate = rate;
    if (vrr)
        host_log("vrr: frame pacing enabled, display %.2f Hz, images capped at %.2f per second, vsync %s\n", hz, rate,
                 g_config.vsync ? "on" : "off");
    else host_log("vrr: off, images at %.2f per second (display %.2f Hz)\n", rate, hz);
}

#define GAME_PERIOD (1001.0 / 30000.0 * 1e9)   /* the game's frame rate (ns) */

void render_loop(void)
{
    Frame *prev = NULL, *cur = NULL;
    uint64_t arrived = 0, pace_until = 0;
    double frame_origin = 0.0;   /* smoothed start of the current game frame, ns */
    uint64_t last_present_start = 0, last_swap_end = 0;
    double swap_avg = 0.0;   /* how long the buffer swap blocks, smoothed */
    double period = GAME_PERIOD;   /* game frame period, measured below */
    uint64_t frame_start = 0, due = 0;   /* when the frame being shown began executing; when the next is due */
    double replay_avg = 0.0;   /* how long an in-between image keeps this thread busy, smoothed */
    int interp = 0, shown = 0;   /* refreshes presented since the frame arrived */
    int whole_shown = 0;         /* cur has been presented as itself (t = 1) */
    int check_replay = SDL_getenv("RECVX_REPLAY_CHECK") && SDL_atoi(SDL_getenv("RECVX_REPLAY_CHECK"));
    float fixed_t = SDL_getenv("RECVX_INTERP_T") ? (float)SDL_atof(SDL_getenv("RECVX_INTERP_T")) : 0.0f;   /* test aid: first refresh shows t */
    FILE* trace = SDL_getenv("RECVX_TRACE_PRESENT") ? fopen(SDL_getenv("RECVX_TRACE_PRESENT"), "w") : NULL;   /* test aid */
    prof_thread(PROF_RIDLE);
    for (;;) {
        Frame* f;
        uint64_t now;
        host_pump_events();
        /* nothing to show yet: wait for the game; otherwise take what has arrived, waiting for
           it until the next refresh is due (a frame arriving meanwhile is executed at once) */
        now = SDL_GetTicksNS();
        f = stream_pop(!cur ? 20 : pace_until > now ? (int)((pace_until - now) / 1000000) : 0);   /* the rest: SDL_DelayPrecise */
        if (f) {
            if (!frame_start) frame_start = SDL_GetTicksNS();   /* its first part (a download splits a frame) */
            prof_push(PROF_EXEC);
            gs_frame_begin();
            stream_exec(f);
            prof_pop();
            if (stream_is_partial(f)) { stream_release(f); continue; }   /* download sync point */
            double predicted_start = frame_origin + GAME_PERIOD;
            double timing_error = (double)frame_start - predicted_start;
            if (!frame_origin || fabs(timing_error) > GAME_PERIOD) frame_origin = (double)frame_start;
            else frame_origin = predicted_start + 0.10 * timing_error;
            due = frame_start + (uint64_t)GAME_PERIOD;
            frame_start = 0;
            now = SDL_GetTicksNS();
            if (arrived) {
                double d = (double)(now - arrived);
                if (d > 10e6 && d < 100e6) period += 0.1 * (d - period);
            }
            arrived = now;
            shown = 0;
            whole_shown = 0;
            prof_push(PROF_INTERP);
            interp = g_config.interpolate && stream_match(cur, f);
            prof_pop();
            gs_frame_executed(interp);
            if (interp && check_replay) gs_replay_check(f);
            stream_release(prev);
            prev = cur;
            cur = f;
        }
        if (!cur) continue;
        int vrr = g_config.vrr;
        double hz = display_hz(), rate = present_hz(hz, vrr);
        uint64_t tick = (uint64_t)(vrr ? ceil(1e9 / rate) : 1e9 / rate);
        int overlay_redraw = vrr && overlay_wants_present();
        vrr_log(vrr, hz, rate);
        if (vrr && last_present_start) {
            /* New images or overlay redraws can interrupt idle polling, within the cap.
               Recompute the earliest time in case the display or frame limit changed. */
            uint64_t earliest = last_present_start + tick;
            if (f || overlay_redraw || pace_until < earliest) pace_until = earliest;
        }
        now = SDL_GetTicksNS();
        if (pace_until > now) {   /* the refresh is not due yet: a frame that arrived is executed, its
                                     image waits for the refresh like any other (shown at once, it cut
                                     the previous image short); woken early (ms timeout): the rest */
            SDL_DelayPrecise(pace_until - now);
            if (!f) continue;
            now = SDL_GetTicksNS();
        }
        {
            /* With a display rate that is a whole multiple of the game's (60/120/240 Hz), step by
               refreshes: t = 1/n, 2/n, ... 1, evenly spaced however the game thread's frame
               delivery jitters against vsync. */
            double n = period * 1e-9 * rate;
            float t;
            uint64_t swap;
            if (!interp) t = 1.0f;
            else if (fixed_t > 0.0f) t = shown ? 1.0f : fixed_t;
            else if (g_config.vsync && !vrr && n > 1.5 && fabs(n - floor(n + 0.5)) < 0.1) t = (float)((shown + 1) / floor(n + 0.5));
            else if (g_config.interpolate == INTERP_OPTIMIZED && last_swap_end) {
                /* Sample the motion at the upcoming refresh. Within half a refresh of
                   the endpoint the completed game frame is the closest pose. */
                double next_refresh = (double)last_swap_end + tick;
                if (next_refresh <= now) next_refresh += tick * (1.0 + floor((now - next_refresh) / tick));
                double phase = (next_refresh - frame_origin) / GAME_PERIOD;
                t = phase >= 1.0 - 0.5 / n ? 1.0f : (float)fmax(0.0, phase);
            } else t = (float)((double)(now - arrived) / period);
            /* the next game frame is already waiting (the game runs below its rate): an
               in-between image of this one would only delay it (a whole replay of the scene) */
            if (t < 1.0f && fixed_t <= 0.0f && stream_queued()) continue;
            /* the GPU is still two frames or images behind most of a refresh later (a heavy
               scene at a high resolution and rate), or a new in-between image would still be
               drawn when the next game frame is due (a scene whose replay costs as much as the
               rest of the frame: the Antarctic pool room facing the pool): this frame gets
               no more in-between images and is shown itself. Replays queued up behind each other,
               or running into the next frame, would hold up that frame's execution, and with it
               the game thread (one frame in flight): the game would slow down, on a slower
               machine to a near halt. Showing nothing instead left the frame itself unshown when
               the next one came first (above 60 Hz, none at all in that room). The due time is
               the game's own rate, not the measured period: that lengthens as the game slows, so
               it would allow more. */
            if (t < 1.0f && fixed_t <= 0.0f && (!gs_gpu_ready(tick / 8 * 7) || now + (uint64_t)replay_avg > due)) {
                interp = 0;
                t = 1.0f;
                replay_avg *= 0.98;   /* tried again after a few seconds: the scene may have got lighter, or the cost was one hitch */
            }
            /* Skip unchanged game images under VRR. Keep interactive overlays responsive
               and present periodically while idle to keep the window up to date. */
            if (vrr && t >= 1.0f && whole_shown && !overlay_redraw && now - last_swap_end < 100000000ull) {
                pace_until = now + tick;   /* wait for the next game frame (stream_pop returns on arrival) */
                continue;
            }
            last_present_start = SDL_GetTicksNS();
            swap = gs_present(cur, t, vrr ? tick : 0);
            if (t >= 1.0f) whole_shown = 1;
            if (t < 1.0f) {   /* exclude pacing and swap waits; a hitch counts as at most one game frame */
                double cost = (double)(SDL_GetTicksNS() - now) - (double)swap;
                replay_avg += ((cost < GAME_PERIOD ? cost : GAME_PERIOD) - replay_avg) / 8;
            }
            last_swap_end = SDL_GetTicksNS();
            shown++;
            if (trace) fprintf(trace, "%llu %.3f %llu %llu\n", (unsigned long long)gs_frame_count(), t, (unsigned long long)(last_present_start / 1000),
                               (unsigned long long)(swap / 1000));
            /* Pace to the display refresh instead of spinning. Without vsync, and with vsync when
               the swap does not wait (the offscreen driver, some compositors): presenting as fast
               as the GPU allows starved the frames themselves (RM_1310 headless: 197 -> 37 ms a
               game frame in vanilla mode). With fixed refresh, a blocking vsync swap can pace
               the loop on its own at the display rate. */
            swap_avg += ((double)swap - swap_avg) / 8;
            if (vrr) pace_until = last_present_start + tick;
            else {   /* on a fixed grid (a late present does not shift the following ones) */
                if (g_config.vsync && swap_avg >= tick / 8 && rate == hz) pace_until = 0;   /* limited: always paced */
                else pace_until = pace_until && pace_until + tick > now ? pace_until + tick : now + tick;
            }
        }
    }
}
