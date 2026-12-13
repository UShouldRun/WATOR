#include "journal_private.h"

Logger logger = {0};  // LOGGER_NULL is a compound literal: not a constant initializer

static u32
  journal_mask = LOG_ALL;
static bool
  journal_color = false;

/* ====================# PUBLIC #==================== */

/**
 * @brief Creates the logger: LOG_ALL levels, or every level when verbose.
 * @return false on allocation failure (the JOURNAL_* macros then do nothing).
 */
bool journal_init(const bool verbose) {
  journal_mask  = verbose ? LOG_DEBUG : LOG_ALL;
  journal_color = isatty(STDERR_FILENO);
  logger        = __journal_create();

  return logger.arena != NULL;
}

// True when the journal shows the debug level.
bool journal_verbose(void) {
  return journal_mask == LOG_DEBUG;
}

/**
 * @brief Ends the open frame, writes its messages to stderr, opens the next.
 *
 * Popped frames are not reclaimed: once half the first arena node is used,
 * a fresh logger replaces this one. If that fails, the old one grows.
 */
void journal_flush(void) {
  if (logger.arena == NULL)
    return;

  const str8 out = logger_frame_end(&logger, journal_mask);
  if (out.str != NULL) {
    fprintf(stderr, "%.*s\n", STR8_FMT(out));
    fflush(stderr);
  }

  if (arena_get_size_used(logger.arena) > JOURNAL_NODE / 2 || arena_get_size_nodes(logger.arena) > 1) {
    const Logger fresh = __journal_create();
    if (fresh.arena != NULL) {
      logger_destroy(logger);
      logger = fresh;
      return;
    }
  }

  logger_frame_begin(&logger);
}

/**
 * @brief Flushes what is left and destroys the logger.
 * @return false if there was no logger.
 */
bool journal_destroy(void) {
  if (logger.arena == NULL)
    return false;

  journal_flush();

  const bool destroyed = logger_destroy(logger);
  logger = LOGGER_NULL;

  return destroyed;
}

/**
 * @brief Emits one printf-style message at `level`, prefixed with its tag.
 *
 * A no-op before journal_init or when the level is masked out (debug,
 * unless verbose).
 */
void journal_emit(const LogLevel level, const u32 line, const char* func, const char* file, const char* fmt, ...) {
  if (logger.arena == NULL || (level & journal_mask) == 0)
    return;

  va_list args;
  va_start(args, fmt);
  const str8 body = string8_vformat_arena(logger.arena, fmt, args);
  va_end(args);

  if (body.str == NULL)
    return;

  logger_emitf(logger, level, line, func, file, "%s%.*s", __journal_tag(level), STR8_FMT(body));
}

/* ====================# PRIVATE #==================== */

Logger __journal_create(void) {
  Logger created = logger_create(JOURNAL_NODE, JOURNAL_NODES);
  if (created.arena == NULL)
    return LOGGER_NULL;

  // A new logger has no frame to emit into yet.
  if (logger_frame_begin(&created) != 0) {
    logger_destroy(created);
    return LOGGER_NULL;
  }

  return created;
}

const char* __journal_tag(const LogLevel level) {
  switch (level) {
    case LOG_INFO:  return journal_color ? JOURNAL_TAG_INFO_COLOR  : JOURNAL_TAG_INFO;
    case LOG_WARN:  return journal_color ? JOURNAL_TAG_WARN_COLOR  : JOURNAL_TAG_WARN;
    case LOG_ERROR: return journal_color ? JOURNAL_TAG_ERROR_COLOR : JOURNAL_TAG_ERROR;
    case LOG_FATAL: return journal_color ? JOURNAL_TAG_FATAL_COLOR : JOURNAL_TAG_FATAL;
    default:        return journal_color ? JOURNAL_TAG_DEBUG_COLOR : JOURNAL_TAG_DEBUG;
  }
}
