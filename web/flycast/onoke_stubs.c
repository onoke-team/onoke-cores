/* Two names Flycast's libretro-common has and RetroArch's (used here) no longer does.
 * Written for Onoke: flycast-wasm links a flycast_stubs.o that comes without its source. */
#include <stddef.h>
#include <string.h>

void fill_short_pathname_representation(char *out, const char *path, size_t size)
{
   const char *slash = strrchr(path, '/');
   const char *name = slash ? slash + 1 : path;
   const char *dot;
   size_t length;
   if (size == 0)
      return;
   /* "disc.zip#track.cue": the part after the mark. */
   if ((dot = strchr(name, '#')))
      name = dot + 1;
   dot = strrchr(name, '.');
   length = dot && dot != name ? (size_t)(dot - name) : strlen(name);
   if (length >= size)
      length = size - 1;
   memcpy(out, name, length);
   out[length] = '\0';
}

void fill_short_pathname_representation_noext(char *out, const char *path, size_t size)
{
   fill_short_pathname_representation(out, path, size);
}
