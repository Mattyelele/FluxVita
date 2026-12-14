/* Saves a downloaded file to the memory card on its own thread, straight to
 * disk so that large pictures need no memory. Portable (pthread, libcurl). */
#ifndef SAVE_H
#define SAVE_H

#include <stdbool.h>
#include <stddef.h>

#define SAVE_MAX (40 * 1024 * 1024)     /* bigger files are refused */

void save_config(const char *ca_file, bool allow_insecure);
/* Starts saving "url" into directory "dir" (created if missing) under a safe
 * form of "name". False if a save is already running. */
bool save_start(const char *url, const char *dir, const char *name);
bool save_active(void);
/* "Saving...", then for a few seconds the result; "" otherwise. */
void save_status(char *out, size_t size);
void save_stop(void);

#endif
