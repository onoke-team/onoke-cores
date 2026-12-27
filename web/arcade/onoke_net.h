/* Onoke: put before every file of the core (-include), so that a game started twice from
 * nothing does exactly the same both times. See onoke_net.c. */
#ifndef ONOKE_NET_H
#define ONOKE_NET_H

/* Memory comes clean: drivers save areas they never write to, and whatever was there before
 * would tell two equal games apart. */
#define malloc onoke_malloc
#define realloc onoke_realloc
/* The game's dice are part of the game. */
#define rand onoke_rand
#define srand onoke_srand
/* In a room everybody has the same time and time zone. */
#define time onoke_time
#define localtime onoke_localtime
/* And nobody's scores or memory cards. */
#define fopen onoke_fopen

#endif
