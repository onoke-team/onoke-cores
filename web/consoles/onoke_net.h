/* Onoke: put before every file of the core (-include). See onoke_net.c. */
#ifndef ONOKE_NET_H
#define ONOKE_NET_H

/* What RetroArch calls is onoke_net.c, and only that calls the core. */
#define retro_api_version game_api_version
#define retro_cheat_reset game_cheat_reset
#define retro_cheat_set game_cheat_set
#define retro_deinit game_deinit
#define retro_get_memory_data game_get_memory_data
#define retro_get_memory_size game_get_memory_size
#define retro_get_region game_get_region
#define retro_get_system_av_info game_get_system_av_info
#define retro_get_system_info game_get_system_info
#define retro_init game_init
#define retro_load_game game_load_game
#define retro_load_game_special game_load_game_special
#define retro_reset game_reset
#define retro_run game_run
#define retro_serialize game_serialize
#define retro_serialize_size game_serialize_size
#define retro_set_audio_sample game_set_audio_sample
#define retro_set_audio_sample_batch game_set_audio_sample_batch
#define retro_set_controller_port_device game_set_controller_port_device
#define retro_set_environment game_set_environment
#define retro_set_input_poll game_set_input_poll
#define retro_set_input_state game_set_input_state
#define retro_set_video_refresh game_set_video_refresh
#define retro_unload_game game_unload_game
#define retro_unserialize game_unserialize

/* Memory comes clean, so that what the core does not fill is the same on every device, and it
 * is known which is the core's, since not all of them give back theirs when closed. */
#define malloc onoke_malloc
#define calloc onoke_calloc
#define realloc onoke_realloc
#define free onoke_free
#define strdup onoke_strdup
/* The game's dice are part of the game. */
#define rand onoke_rand
#define srand onoke_srand
/* In a room everybody has the same time and time zone. */
#define time onoke_time
#define localtime onoke_localtime

#endif
