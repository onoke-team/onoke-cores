/*
 * Onoke: rooms where each device runs the game, and only the buttons travel.
 *
 * That needs every device to be in the same place, to the last bit. A state is not enough: most
 * drivers keep things in variables that are not in it and that a reset does not touch either.
 * So the game is closed, every variable of the core goes back to what it was before opening it,
 * it is opened again, and only then the state goes in. All of it at once, between two frames:
 * RetroArch and the page do not notice.
 *
 * The core is linked as one piece between start.c and end.c (build.sh), so that its variables
 * are in one stretch of memory and none of RetroArch's are.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>
#include <time.h>
#include <emscripten.h>
#include <libretro.h>
#include "onoke_net.h"
#undef malloc
#undef realloc
#undef rand
#undef srand
#undef time
#undef localtime
#undef fopen
/* The headers above were read with the names changed. */
void *malloc(size_t size);
void *realloc(void *old, size_t size);
time_t time(time_t *out);
struct tm *localtime(const time_t *at);
FILE *fopen(const char *path, const char *mode);

extern char onoke_data_start[], onoke_data_end[], onoke_bss_start[], onoke_bss_end[];
extern retro_video_refresh_t video_cb;
extern retro_audio_sample_batch_t audio_batch_cb;
extern retro_input_poll_t poll_cb;
extern retro_input_state_t input_cb;
extern int cpu_getcurrentframe(void);

#define PAGE 4096
#define PORTS 8
/* A state cannot go in before the game has moved. */
#define FRAMES 2
/* What time it is in a room when the game starts: 2003-01-01. */
#define ROOM_TIME 1041379200

/* Not static, and see hidden(): this is in the memory that goes back too. */
struct
{
	char *path;
	char *data;
	/* Of the rest, which is nearly all zeros, only the pages with something. */
	char **pages;
	unsigned device[PORTS];
	bool device_set[PORTS];
	bool room;
	uint64_t seed;
} onoke_net;
#define net onoke_net

void *onoke_malloc(size_t size)
{
	void *p = malloc(size);
	if (p) memset(p, 0, malloc_usable_size(p));
	return p;
}

void *onoke_realloc(void *old, size_t size)
{
	size_t had = old ? malloc_usable_size(old) : 0;
	char *p = realloc(old, size);
	if (p && malloc_usable_size(p) > had) memset(p + had, 0, malloc_usable_size(p) - had);
	return p;
}

void onoke_srand(unsigned seed) { net.seed = seed - 1; }
int onoke_rand(void) { net.seed = 6364136223846793005ULL * net.seed + 1; return net.seed >> 33; }

time_t onoke_time(time_t *out)
{
	time_t now = net.room ? ROOM_TIME + cpu_getcurrentframe() / 60 : time(NULL);
	if (out) *out = now;
	return now;
}

struct tm *onoke_localtime(const time_t *at) { return net.room ? gmtime(at) : localtime(at); }

/* In a room the game starts without the scores and settings of whoever's device it is, and does
 * not leave the room's there. */
bool onoke_net_no_files(void) { return net.room; }

/* FinalBurn Neo opens each of those in a place of its own; all of them are in RetroArch's folder. */
FILE *onoke_fopen(const char *path, const char *mode)
{
	return net.room && strstr(path, "/saves/") ? NULL : fopen(path, mode);
}

/* The compiler takes for granted that writing over the core's memory does not touch the variables
 * of this file, and drops what puts them back. Not if it cannot tell where this points. */
static char *hidden(char *p)
{
	__asm__ volatile("" : "+r"(p) : : "memory");
	return p;
}

static size_t bss_size(void) { return onoke_bss_end - onoke_bss_start; }

/* First thing when a game is opened. */
void onoke_net_opening(const char *path)
{
	size_t at;
	if (net.path) return;
	net.data = malloc(onoke_data_end - onoke_data_start);
	net.pages = calloc(bss_size() / PAGE + 1, sizeof(char *));
	if (!net.data || !net.pages) return;
	memcpy(net.data, onoke_data_start, onoke_data_end - onoke_data_start);
	for (at = 0; at < bss_size(); at += PAGE)
	{
		const char *from = onoke_bss_start + at;
		size_t size = bss_size() - at < PAGE ? bss_size() - at : PAGE, i;
		for (i = 0; i < size && !from[i]; i++) {}
		if (i == size) continue;
		if (!(net.pages[at / PAGE] = malloc(size))) return;
		memcpy(net.pages[at / PAGE], from, size);
	}
	net.path = strdup(path);
}

void onoke_net_plugged(unsigned port, unsigned device)
{
	if (port >= PORTS) return;
	net.device[port] = device;
	net.device_set[port] = true;
}

static void no_video(const void *data, unsigned width, unsigned height, size_t pitch) {}
static size_t no_audio(const int16_t *data, size_t frames) { return frames; }
static void no_poll(void) {}
static int16_t no_input(unsigned port, unsigned device, unsigned index, unsigned id) { return 0; }

/* Starts the game from nothing and puts a state in it. `room` is 0 to go back to playing alone. */
EMSCRIPTEN_KEEPALIVE int onoke_net_load(const uint8_t *state, unsigned size, int room)
{
	const retro_video_refresh_t video = video_cb;
	const retro_audio_sample_batch_t audio = audio_batch_cb;
	const retro_input_poll_t poll = poll_cb;
	const retro_input_state_t input = input_cb;
	struct retro_game_info game = { 0 };
	unsigned i;
	size_t at;

	if (!net.path) return 0;
	retro_unload_game();
	{
		/* What is kept here is not the game's. */
		const typeof(net) mine = net;
		char *const data = hidden(onoke_data_start), *const bss = hidden(onoke_bss_start);
		memcpy(data, mine.data, onoke_data_end - onoke_data_start);
		for (at = 0; at < bss_size(); at += PAGE)
		{
			const size_t left = bss_size() - at < PAGE ? bss_size() - at : PAGE;
			if (mine.pages[at / PAGE]) memcpy(bss + at, mine.pages[at / PAGE], left);
			else memset(bss + at, 0, left);
		}
		net = mine;
	}
	net.seed = 0;
	net.room = room;
	game.path = net.path;
	if (!retro_load_game(&game)) return 0;
	for (i = 0; i < PORTS; i++) if (net.device_set[i]) retro_set_controller_port_device(i, net.device[i]);

	video_cb = no_video;
	audio_batch_cb = no_audio;
	poll_cb = no_poll;
	input_cb = no_input;
	for (i = 0; i < FRAMES; i++) retro_run();
	video_cb = video;
	audio_batch_cb = audio;
	poll_cb = poll;
	input_cb = input;
	/* CPS2 does not know how big its state is until asked. */
	return !size || (retro_serialize_size() == size && retro_unserialize(state, size));
}

/* Whoever goes on alone with the room's game keeps the scores from here on. */
EMSCRIPTEN_KEEPALIVE void onoke_net_end(void) { net.room = false; }
