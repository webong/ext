/* A program in a pseudo-terminal of its own. The engine (lib/pledge) starts it, confines it when it is
 * given a grant, and ends everything that was started in the terminal. Nothing here draws. */
#ifndef EXT_TERMINAL_H
#define EXT_TERMINAL_H
#include "ext_pledge_host.h"

#include <stddef.h>
#include <stdint.h>

typedef struct ext_terminal ext_terminal;

/* launch is a JSON object with what the engine's process_start takes, without "standard" and "terminal":
 * executable, arguments, environment, and maybe directory and sandbox. Nothing runs when this fails; the
 * status is process_start's, and EXT_PLEDGE_IO when there is no terminal to be had. */
ext_pledge_status ext_terminal_start(const char *launch, uint16_t columns, uint16_t rows, ext_terminal **out);

/* What the program wrote: the count, 0 when nothing came within timeout_ms, -1 when nothing has the
 * terminal open any more and everything is read. That can be before the program exits. */
ptrdiff_t ext_terminal_read(ext_terminal *, uint8_t *data, size_t size, int timeout_ms);
/* Types. Returns how much was taken within timeout_ms, which is less than size when the program does not
 * read, or -1. May be called beside ext_terminal_read. */
ptrdiff_t ext_terminal_write(ext_terminal *, const uint8_t *data, size_t size, int timeout_ms);
/* The program hears of it by SIGWINCH. Returns 0, or -1. */
int ext_terminal_resize(ext_terminal *, uint16_t columns, uint16_t rows);

/* -1 while the program runs, else its exit code, or 128 and the signal that ended it. */
int ext_terminal_exit_code(ext_terminal *);
uint64_t ext_terminal_process_id(const ext_terminal *);
/* What confines the program, as the engine reports it: JSON, until ext_terminal_free. */
const char *ext_terminal_boundary(const ext_terminal *);

/* Tells the program that its terminal is going, as closing a terminal window does (SIGHUP). It may end, or
 * not. What it writes is still read. */
void ext_terminal_hang_up(ext_terminal *);
/* Ends everything that runs in the terminal. What was written is still read. The exit code is then no
 * longer known, so ask before. */
void ext_terminal_end(ext_terminal *);
/* Ends what runs and frees it. */
void ext_terminal_free(ext_terminal *);
#endif
