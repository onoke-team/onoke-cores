/*
 * Onoke: rooms where each device runs the game, and only the buttons travel. It goes between
 * RetroArch and any libretro core: onoke_net.h gives the core's functions other names, and
 * those that RetroArch calls are here. The core itself is not touched.
 *
 * Every device must be in the same place, to the last bit, and a state may leave things out.
 * So the core is closed, all of its variables go back to what they were before it was first
 * used, it is opened again, and only then the state goes in. All of it at once, between two
 * frames: RetroArch and the page do not notice.
 *
 * The core is linked as one piece between start.c and end.c (build.sh), so that its variables
 * are in one stretch of memory and none of RetroArch's are.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>
#include <time.h>
#include <emscripten.h>
#include <libretro.h>

extern char onoke_data_start[], onoke_data_end[], onoke_bss_start[], onoke_bss_end[];

/* The core's own functions. */
extern unsigned game_api_version(void);
extern void game_cheat_reset(void);
extern void game_cheat_set(unsigned index, bool enabled, const char *code);
extern void game_deinit(void);
extern void *game_get_memory_data(unsigned id);
extern size_t game_get_memory_size(unsigned id);
extern unsigned game_get_region(void);
extern void game_get_system_av_info(struct retro_system_av_info *info);
extern void game_get_system_info(struct retro_system_info *info);
extern void game_init(void);
extern bool game_load_game(const struct retro_game_info *game);
extern bool game_load_game_special(unsigned type, const struct retro_game_info *info, size_t count);
extern void game_reset(void);
extern void game_run(void);
extern bool game_serialize(void *data, size_t size);
extern size_t game_serialize_size(void);
extern void game_set_audio_sample(retro_audio_sample_t cb);
extern void game_set_audio_sample_batch(retro_audio_sample_batch_t cb);
extern void game_set_controller_port_device(unsigned port, unsigned device);
extern void game_set_environment(retro_environment_t cb);
extern void game_set_input_poll(retro_input_poll_t cb);
extern void game_set_input_state(retro_input_state_t cb);
extern void game_set_video_refresh(retro_video_refresh_t cb);
extern void game_unload_game(void);
extern bool game_unserialize(const void *data, size_t size);
/* Plugs in the adapter that the console needs for more than two players (players.c). */
extern void onoke_plug(unsigned players);

#define PAGE 4096
#define PORTS 8
#define PLAYERS 5
#define BUTTONS 16
/* Buttons that may wait for their frame, of each player. A power of two. */
#define QUEUE 256
#define CHECK_EVERY 120
/* What time it is in a room when the game starts: 2003-01-01. */
#define ROOM_TIME 1041379200

/* Not static, and see hidden(): this is in the memory that goes back too. */
struct
{
	retro_environment_t environment;
	retro_video_refresh_t video;
	retro_audio_sample_t sample;
	retro_audio_sample_batch_t audio;
	retro_input_poll_t poll;
	retro_input_state_t input;
	/* As the core had them before it was first used. */
	char *data;
	/* Of the rest, which is nearly all zeros, only the pages with something. */
	char **pages;
	/* The game as it was opened: RetroArch lets go of it. */
	struct retro_game_info game;
	struct retro_game_info_ext more;
	const struct retro_game_info_ext *more_set;
	bool open;
	unsigned device[PORTS];
	bool device_set[PORTS];
	bool starting;
	uint64_t seed;
	/* The memory that the core has asked for and not given back. The first ones are from before
	 * the program started (C++'s fixed objects): they are never freed, and go back to what
	 * they had then. */
	void **blocks, **fixed;
	size_t block_count, block_room, fixed_count;

	/* 0 when not in a room. */
	unsigned players;
	uint32_t queue[PLAYERS][QUEUE];
	uint32_t first[PLAYERS], last[PLAYERS];
	uint32_t keys[PLAYERS];
	uint32_t pressed;
	uint32_t frame, loads, marked, hash;
	uint8_t *check;
	size_t check_size;
} onoke_net;
#define net onoke_net

static void *took(void *p)
{
	if (!p) return NULL;
	if (net.block_count == net.block_room)
	{
		const size_t room = net.block_room ? net.block_room * 2 : 256;
		void **more = realloc(net.blocks, room * sizeof(void *));
		if (!more) return p;
		net.blocks = more;
		net.block_room = room;
	}
	net.blocks[net.block_count++] = p;
	return p;
}

/* Whether it is to be freed. */
static bool gave_back(void *p)
{
	size_t i;
	for (i = net.block_count; i-- > 0;)
	{
		if (net.blocks[i] != p) continue;
		if (i < net.fixed_count) return false;
		net.blocks[i] = net.blocks[--net.block_count];
		return true;
	}
	return true;
}

void *onoke_malloc(size_t size)
{
	void *p = malloc(size);
	if (p) memset(p, 0, malloc_usable_size(p));
	return took(p);
}

void *onoke_calloc(size_t count, size_t size) { return took(calloc(count, size)); }
char *onoke_strdup(const char *text) { return took(strdup(text)); }
void onoke_free(void *p) { if (p && gave_back(p)) free(p); }

void *onoke_realloc(void *old, size_t size)
{
	const size_t had = old ? malloc_usable_size(old) : 0;
	char *p = onoke_malloc(size);
	if (!p) return NULL;
	if (old) memcpy(p, old, had < size ? had : size);
	onoke_free(old);
	return p;
}

/* C++'s new and delete, for the core that is written in it: RetroArch has none. */
void *_Znwm(size_t size) { return onoke_malloc(size ? size : 1); }
void *_Znam(size_t size) { return onoke_malloc(size ? size : 1); }
void _ZdlPv(void *p) { onoke_free(p); }
void _ZdaPv(void *p) { onoke_free(p); }

void onoke_srand(unsigned seed) { net.seed = seed - 1; }
int onoke_rand(void) { net.seed = 6364136223846793005ULL * net.seed + 1; return net.seed >> 33; }

time_t onoke_time(time_t *out)
{
	time_t now = net.players ? ROOM_TIME + net.frame / 60 : time(NULL);
	if (out) *out = now;
	return now;
}

struct tm *onoke_localtime(const time_t *at) { return net.players ? gmtime(at) : localtime(at); }

/* The compiler takes for granted that writing over the core's memory does not touch the variables
 * of this file, and drops what puts them back. Not if it cannot tell where this points. */
static char *hidden(char *p)
{
	__asm__ volatile("" : "+r"(p) : : "memory");
	return p;
}

static size_t bss_size(void) { return onoke_bss_end - onoke_bss_start; }

/* ── What the core calls ───────────────────────────────────────────────────── */

static bool environment(unsigned command, void *data)
{
	/* RetroArch already knows what the core offers, and would make its options again. */
	if (net.starting)
		switch (command)
		{
			case RETRO_ENVIRONMENT_SET_VARIABLES:
			case RETRO_ENVIRONMENT_SET_CORE_OPTIONS:
			case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_INTL:
			case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2:
			case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL:
			case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY:
			case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_UPDATE_DISPLAY_CALLBACK:
			case RETRO_ENVIRONMENT_SET_CONTROLLER_INFO:
			case RETRO_ENVIRONMENT_SET_SUBSYSTEM_INFO:
			case RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS:
			case RETRO_ENVIRONMENT_SET_CONTENT_INFO_OVERRIDE:
			case RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME:
			case RETRO_ENVIRONMENT_SET_MESSAGE:
			case RETRO_ENVIRONMENT_SET_MESSAGE_EXT:
				return true;
			case RETRO_ENVIRONMENT_GET_GAME_INFO_EXT:
				if (data) *(const struct retro_game_info_ext **)data = net.more_set;
				return data && net.more_set;
		}
	return net.environment(command, data);
}

static void video(const void *data, unsigned width, unsigned height, size_t pitch)
{
	if (!net.starting) net.video(data, width, height, pitch);
}
static void sample(int16_t left, int16_t right) { if (!net.starting) net.sample(left, right); }
static size_t audio(const int16_t *data, size_t frames) { return net.starting ? frames : net.audio(data, frames); }

static void poll(void)
{
	unsigned i;
	if (net.starting) return;
	net.poll();
	if (!net.players) return;
	net.pressed = 0;
	for (i = 0; i < BUTTONS; i++) if (net.input(0, RETRO_DEVICE_JOYPAD, 0, i)) net.pressed |= 1u << i;
}

static int16_t input(unsigned port, unsigned device, unsigned index, unsigned id)
{
	if (net.starting) return 0;
	if (!net.players) return net.input(port, device, index, id);
	/* Nothing but the controllers' buttons travels. */
	if (port >= net.players || (device & RETRO_DEVICE_MASK) != RETRO_DEVICE_JOYPAD) return 0;
	if (id == RETRO_DEVICE_ID_JOYPAD_MASK) return (int16_t)net.keys[port];
	return id < BUTTONS ? (net.keys[port] >> id) & 1 : 0;
}

/* ── What RetroArch calls ──────────────────────────────────────────────────── */

static void remember_the_core(void)
{
	size_t at;
	if (net.data) return;
	net.pages = calloc(bss_size() / PAGE + 1, sizeof(char *));
	for (at = 0; at < bss_size(); at += PAGE)
	{
		const char *from = onoke_bss_start + at;
		size_t size = bss_size() - at < PAGE ? bss_size() - at : PAGE, i;
		for (i = 0; i < size && !from[i]; i++) {}
		if (i < size) memcpy(net.pages[at / PAGE] = malloc(size), from, size);
	}
	net.data = malloc(onoke_data_end - onoke_data_start);
	memcpy(net.data, onoke_data_start, onoke_data_end - onoke_data_start);
	net.fixed_count = net.block_count;
	net.fixed = calloc(net.fixed_count + 1, sizeof(void *));
	for (at = 0; at < net.fixed_count; at++)
	{
		const size_t size = malloc_usable_size(net.blocks[at]);
		memcpy(net.fixed[at] = malloc(size), net.blocks[at], size);
	}
}

static void give_callbacks(void)
{
	game_set_environment(environment);
	game_set_video_refresh(video);
	game_set_audio_sample(sample);
	game_set_audio_sample_batch(audio);
	game_set_input_poll(poll);
	game_set_input_state(input);
}

/* RetroArch asks for this before anything else. */
unsigned retro_api_version(void) { return game_api_version(); }
void retro_set_environment(retro_environment_t cb) { remember_the_core(); net.environment = cb; game_set_environment(environment); }
void retro_set_video_refresh(retro_video_refresh_t cb) { net.video = cb; game_set_video_refresh(video); }
void retro_set_audio_sample(retro_audio_sample_t cb) { net.sample = cb; game_set_audio_sample(sample); }
void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb) { net.audio = cb; game_set_audio_sample_batch(audio); }
void retro_set_input_poll(retro_input_poll_t cb) { net.poll = cb; game_set_input_poll(poll); }
void retro_set_input_state(retro_input_state_t cb) { net.input = cb; game_set_input_state(input); }
void retro_init(void) { game_init(); }
void retro_deinit(void) { game_deinit(); }
void retro_get_system_info(struct retro_system_info *info) { game_get_system_info(info); }
void retro_get_system_av_info(struct retro_system_av_info *info) { game_get_system_av_info(info); }
unsigned retro_get_region(void) { return game_get_region(); }
void retro_reset(void) { if (!net.players) game_reset(); }
void retro_cheat_reset(void) { game_cheat_reset(); }
void retro_cheat_set(unsigned index, bool enabled, const char *code) { if (!net.players) game_cheat_set(index, enabled, code); }
void *retro_get_memory_data(unsigned id) { return game_get_memory_data(id); }
size_t retro_get_memory_size(unsigned id) { return game_get_memory_size(id); }
bool retro_load_game_special(unsigned type, const struct retro_game_info *info, size_t count) { return game_load_game_special(type, info, count); }
size_t retro_serialize_size(void) { return game_serialize_size(); }
bool retro_serialize(void *data, size_t size) { return game_serialize(data, size); }
/* In a room nobody goes back, or to another moment of the game, without the others. */
bool retro_unserialize(const void *data, size_t size) { return !net.players && game_unserialize(data, size); }

void retro_set_controller_port_device(unsigned port, unsigned device)
{
	if (port < PORTS) { net.device[port] = device; net.device_set[port] = true; }
	game_set_controller_port_device(port, device);
}

static char *copy_of(const char *text) { return text ? strdup(text) : NULL; }

static void keep_the_game(const struct retro_game_info *game)
{
	const struct retro_game_info_ext *more = NULL;
	const void *from = game->data;
	void *copy;

	net.game.path = copy_of(game->path);
	net.game.meta = copy_of(game->meta);
	net.game.size = game->size;
	if (net.environment(RETRO_ENVIRONMENT_GET_GAME_INFO_EXT, &more) && more)
	{
		net.more.full_path = copy_of(more->full_path);
		net.more.archive_path = copy_of(more->archive_path);
		net.more.archive_file = copy_of(more->archive_file);
		net.more.dir = copy_of(more->dir);
		net.more.name = copy_of(more->name);
		net.more.ext = copy_of(more->ext);
		net.more.meta = copy_of(more->meta);
		net.more.size = more->size;
		net.more.file_in_archive = more->file_in_archive;
		net.more.persistent_data = true;
		net.more_set = &net.more;
		if (!from) { from = more->data; net.game.size = more->size; }
	}
	net.open = true;
	if (!from) return;
	if (!(copy = malloc(net.game.size))) { net.open = false; return; }
	memcpy(copy, from, net.game.size);
	net.game.data = net.more.data = copy;
}

static void forget_the_game(void)
{
	free((void *)net.game.path);
	free((void *)net.game.meta);
	free((void *)net.game.data);
	free((void *)net.more.full_path);
	free((void *)net.more.archive_path);
	free((void *)net.more.archive_file);
	free((void *)net.more.dir);
	free((void *)net.more.name);
	free((void *)net.more.ext);
	free((void *)net.more.meta);
	memset(&net.game, 0, sizeof(net.game));
	memset(&net.more, 0, sizeof(net.more));
	net.more_set = NULL;
	net.open = false;
}

bool retro_load_game(const struct retro_game_info *game)
{
	if (game) keep_the_game(game);
	if (game_load_game(game)) return true;
	forget_the_game();
	return false;
}

void retro_unload_game(void)
{
	game_unload_game();
	forget_the_game();
}

static void look_at_the_core(void)
{
	const size_t size = game_serialize_size();
	uint32_t hash = 2166136261u;
	size_t i;
	if (size != net.check_size) { free(net.check); net.check = calloc(1, size + 4); net.check_size = size; }
	if (!net.check || !game_serialize(net.check, size)) return;
	for (i = 0; i + 4 <= size; i += 4) hash = (hash ^ *(uint32_t *)(net.check + i)) * 16777619u;
	net.hash = hash;
	net.marked = net.frame;
}

void retro_run(void)
{
	unsigned i;
	if (!net.players) { game_run(); return; }
	for (i = 0; i < net.players; i++)
		if (net.first[i] != net.last[i]) net.keys[i] = net.queue[i][net.first[i]++ % QUEUE];
	game_run();
	net.frame++;
	if (net.frame % CHECK_EVERY == 0) look_at_the_core();
}

/* ── What the page calls ───────────────────────────────────────────────────── */

/* From here on the core stops at each frame until everybody's buttons are here. */
EMSCRIPTEN_KEEPALIVE void onoke_net_start(unsigned players)
{
	net.players = players > PLAYERS ? PLAYERS : players;
	memset(net.first, 0, sizeof(net.first));
	memset(net.last, 0, sizeof(net.last));
	memset(net.keys, 0, sizeof(net.keys));
	net.pressed = net.frame = net.marked = 0;
}
EMSCRIPTEN_KEEPALIVE void onoke_net_stop(void) { net.players = 0; }
EMSCRIPTEN_KEEPALIVE void onoke_net_push(unsigned player, uint32_t keys)
{
	if (player < PLAYERS && net.last[player] - net.first[player] < QUEUE) net.queue[player][net.last[player]++ % QUEUE] = keys;
}
/* Whether RetroArch may go round: everybody's buttons for the next frame are here. */
EMSCRIPTEN_KEEPALIVE int onoke_net_ready(void)
{
	unsigned i;
	for (i = 0; i < net.players; i++) if (net.first[i] == net.last[i]) return 0;
	return 1;
}
EMSCRIPTEN_KEEPALIVE unsigned onoke_net_players(void) { return net.players; }
EMSCRIPTEN_KEEPALIVE uint32_t onoke_net_pressed(void) { return net.pressed; }
EMSCRIPTEN_KEEPALIVE uint32_t onoke_net_frame(void) { return net.frame; }
EMSCRIPTEN_KEEPALIVE uint32_t onoke_net_marked(void) { return net.marked; }
EMSCRIPTEN_KEEPALIVE uint32_t onoke_net_hash(void) { return net.hash; }
EMSCRIPTEN_KEEPALIVE uint32_t onoke_net_loads(void) { return net.loads; }

EMSCRIPTEN_KEEPALIVE unsigned onoke_net_state_size(void) { return net.open ? game_serialize_size() : 0; }
EMSCRIPTEN_KEEPALIVE int onoke_net_state(uint8_t *to, unsigned size) { return game_serialize(to, size); }
EMSCRIPTEN_KEEPALIVE unsigned onoke_net_save_size(void) { return game_get_memory_size(RETRO_MEMORY_SAVE_RAM); }
EMSCRIPTEN_KEEPALIVE uint8_t *onoke_net_save(void) { return game_get_memory_data(RETRO_MEMORY_SAVE_RAM); }

/* Starts the game from nothing and puts a state in it, with the battery's memory of the cartridge. */
EMSCRIPTEN_KEEPALIVE int onoke_net_load(const uint8_t *state, unsigned size, const uint8_t *save, unsigned save_size)
{
	unsigned i;
	size_t at;
	int done;

	if (!net.open) return 0;
	net.starting = true;
	game_unload_game();
	game_deinit();
	while (net.block_count > net.fixed_count) free(net.blocks[--net.block_count]);
	for (at = 0; at < net.fixed_count; at++) memcpy(net.blocks[at], net.fixed[at], malloc_usable_size(net.blocks[at]));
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
	net.frame = net.marked = 0;
	give_callbacks();
	game_init();
	if (!game_load_game(&net.game)) { net.starting = net.open = false; return 0; }
	for (i = 0; i < PORTS; i++) if (net.device_set[i]) game_set_controller_port_device(i, net.device[i]);
	if (net.players > 2) onoke_plug(net.players);
	/* Before running, the Mega Drive answers with the most there can be, and later with what is in use. */
	if (save_size > game_get_memory_size(RETRO_MEMORY_SAVE_RAM)) save_size = 0;
	if (save_size) memcpy(game_get_memory_data(RETRO_MEMORY_SAVE_RAM), save, save_size);
	game_run();
	done = game_unserialize(state, size);
	/* Not every state brings it, and the game has just run. */
	if (save_size) memcpy(game_get_memory_data(RETRO_MEMORY_SAVE_RAM), save, save_size);
	net.starting = false;
	net.loads += done;
	return done;
}

/* For the tests: pieces of memory that the core holds. */
EMSCRIPTEN_KEEPALIVE unsigned onoke_net_blocks(void) { return net.block_count; }
