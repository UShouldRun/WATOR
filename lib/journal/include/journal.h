/**
 * @file journal.h
 * @brief The program's log: one process-wide OdenJournal logger (Public API)
 *
 * * Journal:
 * - What: the logger named `logger`, as OdenJournal's *_emit / *_emitf
 *   macros expect, behind the JOURNAL_* macros below. They add the level
 *   tag (in colour when stderr is a terminal) and do nothing before
 *   journal_init, so library code can log from the tests, which run
 *   without a journal.
 * - When: journal_init once at start, journal_flush after each step (read,
 *   run, write), journal_destroy at exit.
 * - Frames: one frame is always open. journal_flush ends it, writes its
 *   messages to stderr (one line each) and opens the next.
 * - Threads: OdenJournal is not thread-safe. Only the calling thread
 *   logs; worker threads record what went wrong and the caller logs it
 *   after the join.
 * - Verbose: also shows the debug level, with each message's call site.
 * - Time Complexity: O(1) per message (arena), O(frame) per flush.
 *
 * Libraries (github.com/UShouldRun): OdenJournal (logger), on CString8
 * (string8), on Arena-Allocator (alloc) and CVector (vector, header only).
 */
#ifndef __JOURNAL_H__
#define __JOURNAL_H__

#include <stdio.h>

#include "utils.h"

#include <alloc/alloc.h>
#include <string8/string8.h>
#include <logger/logger.h>

// The logger: OdenJournal's emit macros name it directly.
extern Logger logger;

/* ====================# JOURNAL #==================== */

bool journal_init    (const bool verbose);
void journal_flush   (void);
bool journal_destroy (void);
bool journal_verbose (void);

/* ====================# EMIT #==================== */

// Emits one message at `level` with its tag; a no-op without a journal.
void journal_emit    (const LogLevel level, const u32 line, const char* func, const char* file, const char* fmt, ...)
  __attribute__((format(printf, 5, 6)));

#define JOURNAL_INFO(...)  journal_emit(LOG_INFO,       __LINE__, __func__, __FILE__, __VA_ARGS__)
#define JOURNAL_WARN(...)  journal_emit(LOG_WARN,       __LINE__, __func__, __FILE__, __VA_ARGS__)
#define JOURNAL_ERROR(...) journal_emit(LOG_ERROR,      __LINE__, __func__, __FILE__, __VA_ARGS__)
#define JOURNAL_FATAL(...) journal_emit(LOG_FATAL,      __LINE__, __func__, __FILE__, __VA_ARGS__)
#define JOURNAL_DEBUG(...) journal_emit(LOG_DEBUG_INFO, __LINE__, __func__, __FILE__, __VA_ARGS__)

#endif // !__JOURNAL_H__
