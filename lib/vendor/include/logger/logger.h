#ifndef __LOGGER_H__
#define __LOGGER_H__

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <assert.h>

#include <alloc/alloc.h>
#include <string8/string8.h>

typedef enum log_level {
  LOG_NONE        = 0x00,
  LOG_INFO        = 0x01,
  LOG_WARN        = 0x02,
  LOG_ERROR       = 0x04,
  LOG_FATAL       = 0x08,
  LOG_DEBUG_INFO  = 0x10,
  LOG_DEBUG_WARN  = 0x20,
  LOG_DEBUG_ERROR = 0x40,
  LOG_DEBUG_FATAL = 0x80,
  LOG_ALL         = 0x0F,
  LOG_DEBUG       = 0xFF
} LogLevel;

typedef struct log_msg {
  str8 msg;
  LogLevel level;
  u32 line;
  const char* function;
  const char* file;
} LogMsg;

vector_declare(LogMsg)
typedef vector(LogMsg) LogFrame;

vector_declare(LogFrame)
typedef vector(LogFrame) LogContext;

typedef struct logger {
  Arena*     arena;
  LogContext context;
} Logger;

#define LOGGER_NULL (Logger){0}

#define info_emit(msg)  \
  logger_emit(logger, LOG_INFO, __LINE__, __func__, __FILE__, (msg))
#define warn_emit(msg)  \
  logger_emit(logger, LOG_WARN, __LINE__, __func__, __FILE__, (msg))
#define error_emit(msg) \
  logger_emit(logger, LOG_ERROR, __LINE__, __func__, __FILE__, (msg))
#define fatal_emit(msg) \
  logger_emit(logger, LOG_FATAL, __LINE__, __func__, __FILE__, (msg))

#define info_emitf(fmt, ...)  \
  logger_emitf(logger, LOG_INFO, __LINE__, __func__, __FILE__, fmt, __VA_ARGS__)
#define warn_emitf(fmt, ...)  \
  logger_emitf(logger, LOG_WARN, __LINE__, __func__, __FILE__, fmt, __VA_ARGS__)
#define error_emitf(fmt, ...) \
  logger_emitf(logger, LOG_ERROR, __LINE__, __func__, __FILE__, fmt, __VA_ARGS__)
#define fatal_emitf(fmt, ...) \
  logger_emitf(logger, LOG_FATAL, __LINE__, __func__, __FILE__, fmt, __VA_ARGS__)

#define debug_info_emit(msg)  \
  logger_emit(logger, LOG_DEBUG_INFO, __LINE__, __func__, __FILE__, (msg))
#define debug_warn_emit(msg)  \
  logger_emit(logger, LOG_DEBUG_WARN, __LINE__, __func__, __FILE__, (msg))
#define debug_error_emit(msg) \
  logger_emit(logger, LOG_DEBUG_ERROR, __LINE__, __func__, __FILE__, (msg))
#define debug_fatal_emit(msg) \
  logger_emit(logger, LOG_DEBUG_FATAL, __LINE__, __func__, __FILE__, (msg))

#define debug_info_emitf(fmt, ...)  \
  logger_emitf(logger, LOG_DEBUG_INFO, __LINE__, __func__, __FILE__, fmt, __VA_ARGS__)
#define debug_warn_emitf(fmt, ...)  \
  logger_emitf(logger, LOG_DEBUG_WARN, __LINE__, __func__, __FILE__, fmt, __VA_ARGS__)
#define debug_error_emitf(fmt, ...) \
  logger_emitf(logger, LOG_DEBUG_ERROR, __LINE__, __func__, __FILE__, fmt, __VA_ARGS__)
#define debug_fatal_emitf(fmt, ...) \
  logger_emitf(logger, LOG_DEBUG_FATAL, __LINE__, __func__, __FILE__, fmt, __VA_ARGS__)

Logger logger_create      (const u64 s_arena_node, const u64 max_nodes);
bool   logger_destroy     (Logger logger);

i8     logger_frame_begin (Logger* logger);
str8   logger_frame_peek  (Logger* logger, const u32 level_mask);
str8   logger_frame_end   (Logger* logger, const u32 level_mask);

i8     logger_emit        (Logger logger, const LogLevel level, const u32 line, const char* func, const char* file, str8 msg);
i8     logger_emitf       (Logger logger, const LogLevel level, const u32 line, const char* func, const char* file, const char* fmt, ...);

#endif // !__LOGGER_H__
