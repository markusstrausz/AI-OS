#ifndef AIOS_STATE_H
#define AIOS_STATE_H

#include <stddef.h>
#include <stdint.h>

/* The state of the system in one file on a FAT32 volume: all files that live in memory
 * (/home and folders of the user) and what the desktop hands over as extra entries.
 * The format is tar, so it can be opened on other systems, too. */
#define STATE_FILE "/marinios-zustand.tar"

typedef struct { const char *name; const void *data; size_t size; } StateExtra;

/* 0 = saved, -1 = cannot write (full, protected, gone), -2 = too large for memory */
int  state_save(int vol, const StateExtra *extra, int n_extra, size_t *bytes_out);
/* Reads and checks the file; 0 = ok. Extras can then be read until state_close(). */
int  state_open(int vol);
const char *state_extra(const char *name, size_t *size_out); /* ends with '\0' */
int  state_restore_files(void);   /* replaces the files in memory; returns their number */
void state_close(void);

#endif
