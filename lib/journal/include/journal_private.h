/**
 * @file journal_private.h
 * @brief Journal internals: level tags and private prototypes
 *
 * Includes the public API, then the system headers, the tags and the
 * internal functions. Only journal.c includes this header.
 */
#ifndef __JOURNAL_PRIVATE_H__
#define __JOURNAL_PRIVATE_H__

#include "journal.h"

#include <stdarg.h>
#include <unistd.h>

#define JOURNAL_NODE  KB(64)  // arena node: a frame must fit in half of it
#define JOURNAL_NODES 16      // nodes before an allocation fails

/* ====================# TAGS #==================== */

// Prefix of each message, by level: plain, or ANSI-coloured on a terminal.
#define JOURNAL_TAG_INFO         "info: "
#define JOURNAL_TAG_WARN         "warning: "
#define JOURNAL_TAG_ERROR        "error: "
#define JOURNAL_TAG_FATAL        "fatal: "
#define JOURNAL_TAG_DEBUG        "debug: "

#define JOURNAL_TAG_INFO_COLOR   "\x1b[36;1minfo:\x1b[0m "
#define JOURNAL_TAG_WARN_COLOR   "\x1b[33;1mwarning:\x1b[0m "
#define JOURNAL_TAG_ERROR_COLOR  "\x1b[31;1merror:\x1b[0m "
#define JOURNAL_TAG_FATAL_COLOR  "\x1b[35;1mfatal:\x1b[0m "
#define JOURNAL_TAG_DEBUG_COLOR  "\x1b[90mdebug:\x1b[0m "

/* ====================# PRIVATE #==================== */

// A logger with one open frame; LOGGER_NULL on allocation failure.
Logger      __journal_create (void);
// The tag of `level`, coloured when stderr is a terminal.
const char* __journal_tag    (const LogLevel level);

#endif // !__JOURNAL_PRIVATE_H__
