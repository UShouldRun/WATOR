#include "logger_private.h"

// ============================# PUBLIC #===============================

Logger logger_create(const u64 s_arena_node, const u64 max_nodes) {
  Arena* arena = arena_create(s_arena_node, max_nodes);
  if (arena == NULL)
    return LOGGER_NULL;

  LogContext context = vector_init(
    LogFrame,
    LOGCONTEXT_INIT_CAPACITY, LOGFRAME_NULL,
    arena
  );

  return (Logger){
    .arena   = arena,
    .context = context
  };
}

bool logger_destroy(Logger logger) {
  return logger.arena == NULL || arena_destroy(logger.arena);
}

i8 logger_frame_begin(Logger* logger) {
  if (logger->context.array == NULL) {
    logger->context = vector_init(
      LogFrame,
      LOGCONTEXT_INIT_CAPACITY, LOGFRAME_NULL,
      logger->arena
    );
    
    return logger->context.array == NULL ? -1 : 0;
  }

  vector_append(
    LogFrame, &logger->context,
    __logger_create_frame(logger->arena),
    logger->arena
  );
  return 0;
}

str8 logger_frame_peek(Logger* logger, const u32 level_mask) {
  if (logger == NULL)
    return STR8_NULL;

  LogFrame* frame = &logger->context.array[logger->context.s_vector - 1];

  u32 num_logs_in_mask = 0;
  u64 total_out_size = 0;

  for (u64 i = 0; i < frame->s_vector; i++) {
    LogMsg _log = frame->array[i];
    if ((_log.level & level_mask) == 0)
      continue;

    num_logs_in_mask++;
    total_out_size += _log.msg.s_str; // new line + str

    if (
      level_mask == LOG_DEBUG ||
      _log.level >= LOG_DEBUG_INFO
    ) {
      u8 s_line_str = 0;
      for (
        u32 line = _log.line;
        line > 0;
        line /= 10, s_line_str++
      );

      u64 s_location =
        LOGMSG_LOCATION_SIZE_FIXED +
        (u64)s_line_str            +
        strlen(_log.function)      +
        strlen(_log.file);

      if (s_location >= LOGMSG_LOCATION_SIZE_MAX - 1) {
        fprintf(
          stderr,
          __WARN_MSG(LOGGER_LOCATION_SIZE_OVERFLOW_WARN) LOGMSG_LOCATION,
          __LINE__, __func__, __FILE__
        );
      }

      total_out_size += s_location;
    }
  }

  if (num_logs_in_mask == 0)
    return STR8_NULL;

  total_out_size += num_logs_in_mask - 1;
  str8 out = {
    .s_str = total_out_size,
    .str   = arena_alloc(logger->arena, (total_out_size + 1) * sizeof(u8))
  };
  out.str[total_out_size] = '\0';

  u64 out_pos = 0;
  for (u64 i = 0; i < frame->s_vector; i++) {
    LogMsg _log = frame->array[i];
    if ((_log.level & level_mask) == LOG_NONE)
      continue;

    if (out_pos != 0)
      out.str[out_pos++] = '\n';

    memcpy(&out.str[out_pos], _log.msg.str, _log.msg.s_str);
    out_pos += _log.msg.s_str;

    if (
      level_mask == LOG_DEBUG ||
      _log.level >= LOG_DEBUG_INFO
    ) {
      char location[LOGMSG_LOCATION_SIZE_MAX];

      i32 s_location = snprintf(
        location, sizeof(location),
        LOGMSG_LOCATION,
        _log.line, _log.function, _log.file
      );

      memcpy(&out.str[out_pos], location, s_location);
      out_pos += s_location;
    }
  }

  return out;
}

str8 logger_frame_end(Logger* logger, const u32 level_mask) {
  if (logger == NULL)
    return STR8_NULL;
  str8 out = logger_frame_peek(logger, level_mask);
  logger->context.s_vector--;
  return out;
}

i8 logger_emit(Logger logger, const LogLevel level, const u32 line, const char* func, const char* file, str8 msg) {
  if (logger.context.array == NULL) {
    fprintf(
      stderr,
      __ERROR_MSG(LOGGER_CONTEXT_NULL_ERROR) LOGMSG_LOCATION,
      __LINE__, __func__, __FILE__
    );
    return -1;
  }

  LogFrame* frame = &logger.context.array[logger.context.s_vector - 1];

  vector_append(
    LogMsg, frame,
    LOG_MSG(level, msg, line, func, file),
    logger.arena
  );

  return 0;
}

i8 logger_emitf(Logger logger, const LogLevel level, const u32 line, const char* func, const char* file, const char* fmt, ...) {
  if (logger.context.array == NULL) {
    fprintf(
      stderr,
      __ERROR_MSG(LOGGER_CONTEXT_NULL_ERROR) LOGMSG_LOCATION,
      __LINE__, __func__, __FILE__
    );

    return -1;
  }

  va_list args;
  va_start(args, fmt);
  str8 msg = string8_vformat_arena(logger.arena, fmt, args);
  va_end(args);

  LogFrame* frame = &logger.context.array[logger.context.s_vector - 1];

  vector_append(
    LogMsg, frame,
    LOG_MSG(level, msg, line, func, file),
    logger.arena
  );

  return 0;
}

// ============================# PRIVATE #===============================

static inline LogFrame __logger_create_frame(Arena* arena) {
  return vector_init(
    LogMsg,
    LOGFRAME_INIT_CAPACITY, LOGMSG_NULL,
    arena
  );
}
