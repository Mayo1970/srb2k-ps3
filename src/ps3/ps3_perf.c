#include <string.h>
#include <sys/systime.h>

#include "../doomdef.h"
#include "../command.h"
#include "../console.h"
#include "../doomstat.h"
#include "../p_tick.h" // leveltime
#include "ps3_perf.h"

#define PERF_PERIOD_SECS 2.0

extern uint32_t ps3gl_TakeMergedDraws(void); // returns merged draws since last call and resets

int ps3_perf_on = 0;
int ps3_perf_fine = 1;
static int perf_period_fine = 1; // fine mode of the period being collected
static unsigned int perf_period_index;

// Debug and profile builds report over UDP from boot, so a hardware run needs no console input.
#if defined(PS3_DEBUG) || defined(PS3_PROFILE)
consvar_t cv_ps3perf = {"ps3_perf", "On", 0, CV_OnOff, NULL, 0, NULL, NULL, 0, 0, NULL};
#else
consvar_t cv_ps3perf = {"ps3_perf", "Off", 0, CV_OnOff, NULL, 0, NULL, NULL, 0, 0, NULL};
#endif

// Auto: per-object probes alternate on/off by period, so the report shows their own cost.
static CV_PossibleValue_t ps3perffine_cons_t[] = {{0, "Off"}, {1, "On"}, {2, "Auto"}, {0, NULL}};
consvar_t cv_ps3perffine = {"ps3_perffine", "Auto", 0, ps3perffine_cons_t, NULL, 0, NULL, NULL, 0, 0, NULL};

static int PerfFineForPeriod(unsigned int index)
{
	if (cv_ps3perffine.value == 2)
		return !(index & 1);
	return cv_ps3perffine.value != 0;
}

static unsigned long long perf_freq; // timebase ticks per second, cached on first use
static unsigned long long perf_start[PS3_PERF_COUNT];
static unsigned long long perf_acc[PS3_PERF_COUNT]; // ticks in the current frame
static unsigned long long perf_draw_start[PS3_PERF_COUNT]; // DRAWS count at Begin
static unsigned long long perf_draws[PS3_PERF_COUNT]; // draws inside the bucket, this frame
static unsigned long long perf_draws_sum[PS3_PERF_COUNT]; // draws inside the bucket, over the period
static unsigned long long perf_calls[PS3_PERF_COUNT]; // Begin calls for the bucket, this frame
static unsigned long long perf_calls_sum[PS3_PERF_COUNT]; // same, over the period
static unsigned long long perf_last_stamp;
static int perf_have_stamp;
static unsigned long long perf_cnt[PS3_PERF_CNT_COUNT]; // events in the current frame
static unsigned long long perf_cnt_sum[PS3_PERF_CNT_COUNT]; // events summed over the period
static unsigned long long perf_merged_sum; // ps3gl merged draws summed over the period
static unsigned long long gl_snap[PS3_PERF_COUNT][3]; // GLPOLY, GLTEX, GLSUBMIT ticks at Begin
static unsigned long long gl_poly_in[PS3_PERF_COUNT]; // GLPOLY ticks inside the bucket, this frame
static unsigned long long gl_tex_in[PS3_PERF_COUNT];
static unsigned long long gl_submit_in[PS3_PERF_COUNT];
static unsigned long long gl_poly_sum[PS3_PERF_COUNT]; // same, over the period
static unsigned long long gl_tex_sum[PS3_PERF_COUNT];
static unsigned long long gl_submit_sum[PS3_PERF_COUNT];

static double perf_sum[PS3_PERF_COUNT]; // ms, summed over frames of the period
static double perf_max[PS3_PERF_COUNT];
static double perf_frame_sum;
static double perf_frame_max;
static double perf_load_frame_max; // worst single-frame sum of the four load buckets
static unsigned long long perf_draws_max; // max DRAWS in one frame of the period
static double perf_period_secs;
static unsigned int perf_period_frames;

static double perf_gpu_sum, perf_gpu_max; // ms
static double perf_gpu_screens;
static unsigned int perf_gpu_frames;

static double PerfMs(unsigned long long ticks)
{
	return (double)ticks * 1000.0 / (double)perf_freq;
}

static unsigned int PerfAvgDraws(unsigned long long sum, double n)
{
	return (unsigned int)((double)sum / n + 0.5);
}

static double PerfUsPerDraw(int bucket)
{
	if (!perf_draws_sum[bucket])
		return 0.0;
	return perf_sum[bucket] * 1000.0 / (double)perf_draws_sum[bucket];
}

static double PerfUsPerCall(int bucket)
{
	if (!perf_calls_sum[bucket])
		return 0.0;
	return perf_sum[bucket] * 1000.0 / (double)perf_calls_sum[bucket];
}

static void PerfPrintVram(void)
{
	ps3gl_vram_stats_t vram;

	ps3gl_VramStats(&vram);
	CONS_Printf("vram: textures %.1f MB models %.1f MB free %.1f MB | failed %u (last %u KB)\n",
		vram.textures / 1048576.0, vram.models / 1048576.0, vram.free / 1048576.0,
		(unsigned int)vram.fails, (unsigned int)(vram.fail_bytes >> 10));
}

static void PerfResetPeriod(void)
{
	memset(perf_sum, 0, sizeof perf_sum);
	memset(perf_max, 0, sizeof perf_max);
	memset(perf_cnt_sum, 0, sizeof perf_cnt_sum);
	memset(perf_draws_sum, 0, sizeof perf_draws_sum);
	memset(perf_calls_sum, 0, sizeof perf_calls_sum);
	perf_merged_sum = 0;
	perf_gpu_sum = perf_gpu_max = perf_gpu_screens = 0.0;
	perf_gpu_frames = 0;
	memset(gl_poly_sum, 0, sizeof gl_poly_sum);
	memset(gl_tex_sum, 0, sizeof gl_tex_sum);
	memset(gl_submit_sum, 0, sizeof gl_submit_sum);
	perf_frame_sum = 0.0;
	perf_frame_max = 0.0;
	perf_load_frame_max = 0.0;
	perf_draws_max = 0;
	perf_period_secs = 0.0;
	perf_period_frames = 0;
}

void PS3_Perf_BeginImpl(int bucket)
{
	perf_start[bucket] = __builtin_ppc_get_timebase();
	perf_draw_start[bucket] = perf_cnt[PS3_PERF_CNT_DRAWS];
	perf_calls[bucket]++;
	gl_snap[bucket][0] = perf_acc[PS3_PERF_GLPOLY];
	gl_snap[bucket][1] = perf_acc[PS3_PERF_GLTEX];
	gl_snap[bucket][2] = perf_acc[PS3_PERF_GLSUBMIT];
}

// Nested buckets (SHADOW inside DRAWSPR) each keep their own diff, so their draws overlap by design.
void PS3_Perf_EndImpl(int bucket)
{
	gl_poly_in[bucket] += perf_acc[PS3_PERF_GLPOLY] - gl_snap[bucket][0];
	gl_tex_in[bucket] += perf_acc[PS3_PERF_GLTEX] - gl_snap[bucket][1];
	gl_submit_in[bucket] += perf_acc[PS3_PERF_GLSUBMIT] - gl_snap[bucket][2];
	perf_acc[bucket] += __builtin_ppc_get_timebase() - perf_start[bucket];
	perf_draws[bucket] += perf_cnt[PS3_PERF_CNT_DRAWS] - perf_draw_start[bucket];
}

void PS3_Perf_Count(int counter, unsigned n)
{
	if (!ps3_perf_on)
		return;
	perf_cnt[counter] += n;
}

void PS3_Perf_Gpu(unsigned long long ns, double screens)
{
	double ms = (double)ns / 1000000.0;

	perf_gpu_sum += ms;
	perf_gpu_screens += screens;
	if (ms > perf_gpu_max)
		perf_gpu_max = ms;
	perf_gpu_frames++;
}

unsigned long long PS3_Perf_LoadStart(void)
{
	if (!ps3_perf_on || !perf_freq || gamestate != GS_LEVEL || !leveltime)
		return 0;
	return __builtin_ppc_get_timebase();
}

void PS3_Perf_LoadEnd(unsigned long long start, const char *kind, const char *name)
{
	double ms;

	if (!start)
		return;
	ms = PerfMs(__builtin_ppc_get_timebase() - start);
	if (ms >= 1.0)
		CONS_Printf("slow load: %s %.32s %.1fms at tic %u\n", kind, name, ms, (unsigned int)leveltime);
}

void PS3_Perf_FrameEnd(void)
{
	unsigned long long now = __builtin_ppc_get_timebase();
	unsigned long long load_ticks;
	double frame_ms, n, fps, bsp_walk;
	unsigned int draws_total, draws_batch, draws_drawspr, draws_shadow, draws_nodes;
	unsigned int calls_plain, calls_precip, calls_md2;
	long draws_other;
	int i;

	ps3_perf_on = cv_ps3perf.value;
	ps3_perf_fine = perf_period_fine;
	if (!ps3_perf_on)
	{
		perf_have_stamp = 0;
		(void)ps3gl_TakeMergedDraws();
		memset(perf_acc, 0, sizeof perf_acc);
		memset(perf_draws, 0, sizeof perf_draws);
		memset(perf_calls, 0, sizeof perf_calls);
		memset(perf_cnt, 0, sizeof perf_cnt);
		memset(gl_poly_in, 0, sizeof gl_poly_in);
		memset(gl_tex_in, 0, sizeof gl_tex_in);
		memset(gl_submit_in, 0, sizeof gl_submit_in);
		PerfResetPeriod();
		return;
	}

	if (!perf_freq)
		perf_freq = sysGetTimebaseFrequency();

	// The first frame has no previous stamp, so it only starts the clock.
	if (!perf_have_stamp)
	{
		perf_have_stamp = 1;
		perf_period_fine = PerfFineForPeriod(perf_period_index);
		ps3_perf_fine = perf_period_fine;
		(void)ps3gl_TakeMergedDraws();
		perf_last_stamp = now;
		memset(perf_acc, 0, sizeof perf_acc);
		memset(perf_draws, 0, sizeof perf_draws);
		memset(perf_calls, 0, sizeof perf_calls);
		memset(perf_cnt, 0, sizeof perf_cnt);
		memset(gl_poly_in, 0, sizeof gl_poly_in);
		memset(gl_tex_in, 0, sizeof gl_tex_in);
		memset(gl_submit_in, 0, sizeof gl_submit_in);
		return;
	}

	perf_merged_sum += ps3gl_TakeMergedDraws();
	frame_ms = PerfMs(now - perf_last_stamp);
	perf_last_stamp = now;
	perf_frame_sum += frame_ms;
	if (frame_ms > perf_frame_max)
		perf_frame_max = frame_ms;

	load_ticks = perf_acc[PS3_PERF_TEXGEN] + perf_acc[PS3_PERF_PATCHGEN]
		+ perf_acc[PS3_PERF_FLATGEN] + perf_acc[PS3_PERF_SFXLOAD];
	if (PerfMs(load_ticks) > perf_load_frame_max)
		perf_load_frame_max = PerfMs(load_ticks);

	for (i = 0; i < PS3_PERF_COUNT; i++)
	{
		double ms = PerfMs(perf_acc[i]);
		perf_sum[i] += ms;
		if (ms > perf_max[i])
			perf_max[i] = ms;
		perf_acc[i] = 0;
		perf_draws_sum[i] += perf_draws[i];
		perf_draws[i] = 0;
		perf_calls_sum[i] += perf_calls[i];
		perf_calls[i] = 0;
		gl_poly_sum[i] += gl_poly_in[i];
		gl_poly_in[i] = 0;
		gl_tex_sum[i] += gl_tex_in[i];
		gl_tex_in[i] = 0;
		gl_submit_sum[i] += gl_submit_in[i];
		gl_submit_in[i] = 0;
	}

	if (perf_cnt[PS3_PERF_CNT_DRAWS] > perf_draws_max)
		perf_draws_max = perf_cnt[PS3_PERF_CNT_DRAWS];
	for (i = 0; i < PS3_PERF_CNT_COUNT; i++)
	{
		perf_cnt_sum[i] += perf_cnt[i];
		perf_cnt[i] = 0;
	}

	perf_period_secs += frame_ms / 1000.0;
	perf_period_frames++;
	if (perf_period_secs < PERF_PERIOD_SECS)
		return;

	n = (double)perf_period_frames;
	fps = (double)perf_period_frames / perf_period_secs;

	draws_total = PerfAvgDraws(perf_cnt_sum[PS3_PERF_CNT_DRAWS], n);
	draws_batch = PerfAvgDraws(perf_draws_sum[PS3_PERF_BATCH], n);
	draws_drawspr = PerfAvgDraws(perf_draws_sum[PS3_PERF_DRAWSPR], n);
	draws_shadow = PerfAvgDraws(perf_draws_sum[PS3_PERF_SHADOW], n);
	draws_nodes = PerfAvgDraws(perf_draws_sum[PS3_PERF_NODES], n);
	calls_plain = PerfAvgDraws(perf_calls_sum[PS3_PERF_SPR_PLAIN], n);
	calls_precip = PerfAvgDraws(perf_calls_sum[PS3_PERF_SPR_PRECIP], n);
	calls_md2 = PerfAvgDraws(perf_calls_sum[PS3_PERF_SPR_MD2], n);
	// Rounded per-source averages can sum past the total, so clamp.
	draws_other = (long)draws_total - (long)draws_batch - (long)draws_drawspr - (long)draws_nodes;
	if (draws_other < 0)
		draws_other = 0;

	CONS_Printf("PS3 %u fps  frame %.1f/%.1f  tic %.1f/%.1f  draw %.1f/%.1f  hud %.2f/%.2f (%u draws)  fine %s\n",
		(unsigned int)(fps + 0.5),
		perf_frame_sum / n, perf_frame_max,
		perf_sum[PS3_PERF_TIC] / n, perf_max[PS3_PERF_TIC],
		perf_sum[PS3_PERF_DRAW] / n, perf_max[PS3_PERF_DRAW],
		perf_sum[PS3_PERF_HUD] / n, perf_max[PS3_PERF_HUD],
		PerfAvgDraws(perf_draws_sum[PS3_PERF_HUD], n),
		perf_period_fine ? "on" : "off");
	CONS_Printf("bsp %.1f/%.1f  batch %.1f/%.1f  spr %.1f/%.1f  flip %.1f/%.1f  snd %.2f  lua %.2f  sleep %.1f\n",
		perf_sum[PS3_PERF_BSP] / n, perf_max[PS3_PERF_BSP],
		perf_sum[PS3_PERF_BATCH] / n, perf_max[PS3_PERF_BATCH],
		perf_sum[PS3_PERF_SPRITES] / n, perf_max[PS3_PERF_SPRITES],
		perf_sum[PS3_PERF_FLIP] / n, perf_max[PS3_PERF_FLIP],
		perf_sum[PS3_PERF_SOUND] / n,
		perf_sum[PS3_PERF_LUA] / n,
		perf_sum[PS3_PERF_SLEEP] / n);
	CONS_Printf("planes %.1f/%.1f  walls %.1f/%.1f  addspr %.1f/%.1f  sort %.1f  drawspr %.1f/%.1f  nodes %.1f/%.1f  draws %u/%u\n",
		perf_sum[PS3_PERF_PLANES] / n, perf_max[PS3_PERF_PLANES],
		perf_sum[PS3_PERF_WALLS] / n, perf_max[PS3_PERF_WALLS],
		perf_sum[PS3_PERF_ADDSPR] / n, perf_max[PS3_PERF_ADDSPR],
		perf_sum[PS3_PERF_SORTSPR] / n,
		perf_sum[PS3_PERF_DRAWSPR] / n, perf_max[PS3_PERF_DRAWSPR],
		perf_sum[PS3_PERF_NODES] / n, perf_max[PS3_PERF_NODES],
		(unsigned int)((double)perf_cnt_sum[PS3_PERF_CNT_DRAWS] / n + 0.5),
		(unsigned int)perf_draws_max);
	CONS_Printf("loads: tex %u %.1fms  patch %u %.1fms  flat %u %.1fms  sfx %u %.1fms  (worst frame %.1fms)\n",
		(unsigned int)perf_cnt_sum[PS3_PERF_CNT_TEXGEN], perf_sum[PS3_PERF_TEXGEN],
		(unsigned int)perf_cnt_sum[PS3_PERF_CNT_PATCHGEN], perf_sum[PS3_PERF_PATCHGEN],
		(unsigned int)perf_cnt_sum[PS3_PERF_CNT_FLATGEN], perf_sum[PS3_PERF_FLATGEN],
		(unsigned int)perf_cnt_sum[PS3_PERF_CNT_SFXLOAD], perf_sum[PS3_PERF_SFXLOAD],
		perf_load_frame_max);
	CONS_Printf("draws/frame: total %u  batch %u  drawspr %u (shadow %u)  nodes %u  other %u\n",
		draws_total, draws_batch, draws_drawspr, draws_shadow, draws_nodes, (unsigned int)draws_other);
	CONS_Printf("gl: poly %.2f tex %.2f submit %.2f | drawspr gl %.2f of %.2f (%.1fus/draw) | nodes gl %.2f of %.2f (%.1fus/draw) | other submit %.2f\n",
		perf_sum[PS3_PERF_GLPOLY] / n, perf_sum[PS3_PERF_GLTEX] / n, perf_sum[PS3_PERF_GLSUBMIT] / n,
		PerfMs(gl_poly_sum[PS3_PERF_DRAWSPR] + gl_tex_sum[PS3_PERF_DRAWSPR]) / n, perf_sum[PS3_PERF_DRAWSPR] / n,
		PerfUsPerDraw(PS3_PERF_DRAWSPR),
		PerfMs(gl_poly_sum[PS3_PERF_NODES] + gl_tex_sum[PS3_PERF_NODES]) / n, perf_sum[PS3_PERF_NODES] / n,
		PerfUsPerDraw(PS3_PERF_NODES),
		(perf_sum[PS3_PERF_GLSUBMIT] - PerfMs(gl_submit_sum[PS3_PERF_DRAWSPR])
			- PerfMs(gl_submit_sum[PS3_PERF_NODES]) - PerfMs(gl_submit_sum[PS3_PERF_BATCH])) / n);
	CONS_Printf("spr: plain %.2f (%u) split %.2f precip %.2f (%u) md2 %.2f (%u) | patch %.2f mapped %.2f light %.2f | per plain %.1fus\n",
		perf_sum[PS3_PERF_SPR_PLAIN] / n, calls_plain,
		perf_sum[PS3_PERF_SPR_SPLIT] / n,
		perf_sum[PS3_PERF_SPR_PRECIP] / n, calls_precip,
		perf_sum[PS3_PERF_SPR_MD2] / n, calls_md2,
		perf_sum[PS3_PERF_SPR_PATCH] / n,
		perf_sum[PS3_PERF_SPR_MAPPED] / n,
		perf_sum[PS3_PERF_SPR_LIGHT] / n,
		PerfUsPerCall(PS3_PERF_SPR_PLAIN));
	CONS_Printf("glin: batch poly %.2f submit %.2f | drawspr poly %.2f submit %.2f | nodes poly %.2f submit %.2f | bsp poly %.2f submit %.2f\n",
		PerfMs(gl_poly_sum[PS3_PERF_BATCH]) / n, PerfMs(gl_submit_sum[PS3_PERF_BATCH]) / n,
		PerfMs(gl_poly_sum[PS3_PERF_DRAWSPR]) / n, PerfMs(gl_submit_sum[PS3_PERF_DRAWSPR]) / n,
		PerfMs(gl_poly_sum[PS3_PERF_NODES]) / n, PerfMs(gl_submit_sum[PS3_PERF_NODES]) / n,
		PerfMs(gl_poly_sum[PS3_PERF_BSP]) / n, PerfMs(gl_submit_sum[PS3_PERF_BSP]) / n);

	CONS_Printf("bsp split: seg %.2f (%u) clip %.2f bbox %.2f (%u) | merged %u/frame\n",
		perf_sum[PS3_PERF_SEG] / n, PerfAvgDraws(perf_cnt_sum[PS3_PERF_CNT_SEGS], n),
		perf_sum[PS3_PERF_CLIP] / n,
		perf_sum[PS3_PERF_BBOX] / n, PerfAvgDraws(perf_cnt_sum[PS3_PERF_CNT_BBOX], n),
		PerfAvgDraws(perf_merged_sum, n));

		bsp_walk = (perf_sum[PS3_PERF_BSP] - perf_sum[PS3_PERF_SUBSECTOR] - perf_sum[PS3_PERF_BBOX]) / n;
		if (bsp_walk < 0.0)
			bsp_walk = 0.0;
		CONS_Printf("subsector: total %.2f (%u) setup %.2f fofloop %.2f polyobj %.2f | bsp walk %.2f\n",
			perf_sum[PS3_PERF_SUBSECTOR] / n, PerfAvgDraws(perf_cnt_sum[PS3_PERF_CNT_SUBSECTORS], n),
			perf_sum[PS3_PERF_SUBSETUP] / n,
			perf_sum[PS3_PERF_FOFLOOP] / n,
			perf_sum[PS3_PERF_POLYOBJ] / n,
			bsp_walk);
	CONS_Printf("kept: segs %u made %u | planes %u made %u | %u KB | stale %u\n",
		PerfAvgDraws(perf_cnt_sum[PS3_PERF_CNT_SEGKEPT], n),
		PerfAvgDraws(perf_cnt_sum[PS3_PERF_CNT_SEGMADE], n),
		PerfAvgDraws(perf_cnt_sum[PS3_PERF_CNT_PLANEKEPT], n),
		PerfAvgDraws(perf_cnt_sum[PS3_PERF_CNT_PLANEMADE], n),
		PerfAvgDraws(perf_cnt_sum[PS3_PERF_CNT_KEPTKB], n),
		(unsigned int)perf_cnt_sum[PS3_PERF_CNT_KEPTSTALE]);
	CONS_Printf("batch: total %.2f sort %.2f submit %.2f | spu wait %.2f jobs %u fb %u\n",
		perf_sum[PS3_PERF_BATCH] / n, perf_sum[PS3_PERF_BATCHSORT] / n,
		PerfMs(gl_submit_sum[PS3_PERF_BATCH]) / n,
		perf_sum[PS3_PERF_SPUWAIT] / n,
		PerfAvgDraws(perf_cnt_sum[PS3_PERF_CNT_SPU_JOBS], n),
		PerfAvgDraws(perf_cnt_sum[PS3_PERF_CNT_SPU_FALLBACKS], n));
	CONS_Printf("gpu: %.1f/%.1f (%u frames) | drops %u | nodes %u (planes %u) changes: kind %u tex %u light %u | px %.2fx zcull %d\n",
		perf_gpu_frames ? perf_gpu_sum / perf_gpu_frames : 0.0, perf_gpu_max, perf_gpu_frames,
		PerfAvgDraws(perf_cnt_sum[PS3_PERF_CNT_DROPS], n),
		PerfAvgDraws(perf_cnt_sum[PS3_PERF_CNT_NODES], n),
		PerfAvgDraws(perf_cnt_sum[PS3_PERF_CNT_NODEPLANES], n),
		PerfAvgDraws(perf_cnt_sum[PS3_PERF_CNT_NODEKIND], n),
		PerfAvgDraws(perf_cnt_sum[PS3_PERF_CNT_NODETEX], n),
		PerfAvgDraws(perf_cnt_sum[PS3_PERF_CNT_NODELIGHT], n),
		perf_gpu_frames ? perf_gpu_screens / perf_gpu_frames : 0.0, cv_ps3zcull.value);
	PerfPrintVram();

	PerfResetPeriod();
	// The next period starts with the next frame, so the switch never splits a Begin/End pair.
	perf_period_index++;
	perf_period_fine = PerfFineForPeriod(perf_period_index);
	ps3_perf_fine = perf_period_fine;
}
