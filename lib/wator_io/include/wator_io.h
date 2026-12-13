/**
 * @file wator_io.h
 * @brief Reading and writing Wa-Tor worlds (Public API)
 *
 * * WatorIo:
 * - What: loads a Wator world from an input and writes it back, in one of
 *   two formats with the same interface inside (wator_io_private.h):
 *     text:   the course format, a parameter line and one "OBJECT X Y"
 *             line per object; the default, on stdin and stdout;
 *     binary: wator_format.h, a header and the grid at 2 bits per cell,
 *             for the extra, larger worlds.
 *   Reading tells the format by the first bytes; writing takes it.
 * - When: once before wator_run (read or load) and once after (write or
 *   print).
 * - Threads: wator_io_read and wator_io_write split the parsing and the
 *   formatting over s_threads threads, and write a regular file with one
 *   pwrite per piece; one thread in the sequential build. wator_io_load and
 *   wator_io_print are the one-thread FILE* versions (tests).
 * - Errors: logged to the journal (journal.h); the call returns false and
 *   leaves the world without buffers.
 * - Time Complexity: O(R * C / T + N / T) to read or write R x C cells
 *   and N objects on T threads.
 * - Space Complexity: the input, mapped (a regular file) or read into one
 *   buffer (a pipe); the output, formatted whole before it is written.
 */
#ifndef __WATOR_IO_H__
#define __WATOR_IO_H__

#include <stdio.h>

#include "wator.h"

typedef enum wator_io_format WatorIoFormat;

enum wator_io_format {
  WATOR_IO_TEXT   = 0,  // the course format
  WATOR_IO_BINARY = 1,  // wator_format.h
};

/* ====================# FILES #==================== */

/*
  wator_io_read: a file, or stdin when path is NULL or "-", in either
  format. wator_io_write: world[0] to a file, or stdout when path is NULL
  or "-"; N_GEN is the generations left (0 after wator_run, all of them
  for a world never run: a conversion).
*/
bool wator_io_read  (Wator* wator, const char* path, const i32 s_threads);
bool wator_io_write (const Wator* wator, const char* path, const WatorIoFormat format, const i32 s_threads);

/* ====================# STREAMS #==================== */

// One thread; wator_io_print writes text with N_GEN 0, as the course wants.
bool wator_io_load  (Wator* wator, FILE* in);
bool wator_io_print (const Wator* wator, FILE* out);

#endif // !__WATOR_IO_H__
