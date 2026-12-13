#ifndef __LOGGER_PRIVATE_H__
#define __LOGGER_PRIVATE_H__

#include "logger.h"

#define LOGMSG_NULL      (LogMsg){0}
#define LOGFRAME_NULL    (LogFrame){0}
#define LOGCONTEXT_NULL  (LogContext){0}

#define LOGCONTEXT_INIT_CAPACITY 10
#define LOGFRAME_INIT_CAPACITY   4

#define LOGMSG_LOCATION            " in line %d in function %s in file %s"
#define LOGMSG_LOCATION_SIZE_FIXED 31
#define LOGMSG_LOCATION_SIZE_MAX   256

#define LOGGER_NULL_ERROR                  "uninitialized logger"
#define LOGGER_CONTEXT_NULL_ERROR          "uninitialized logger context"
#define LOGGER_LOCATION_SIZE_OVERFLOW_WARN "location string overflow of max size (resolved -> truncated)"

#define LOG_MSG(_level, _msg, _line, _func, _file) \
  ((LogMsg){ .msg = (_msg), .level = (_level), .line = (_line), .function = (_func), .file = (_file)})

#define ANSI_RESET          "\x1b[0m"

// Regular colors
#define ANSI_BLACK          "\x1b[30m"
#define ANSI_RED            "\x1b[31m"
#define ANSI_GREEN          "\x1b[32m"
#define ANSI_YELLOW         "\x1b[33m"
#define ANSI_BLUE           "\x1b[34m"
#define ANSI_MAGENTA        "\x1b[35m"
#define ANSI_CYAN           "\x1b[36m"
#define ANSI_WHITE          "\x1b[37m"

// Bright colors
#define ANSI_BRIGHT_BLACK   "\x1b[90m"
#define ANSI_BRIGHT_RED     "\x1b[91m"
#define ANSI_BRIGHT_GREEN   "\x1b[92m"
#define ANSI_BRIGHT_YELLOW  "\x1b[93m"
#define ANSI_BRIGHT_BLUE    "\x1b[94m"
#define ANSI_BRIGHT_MAGENTA "\x1b[95m"
#define ANSI_BRIGHT_CYAN    "\x1b[96m"
#define ANSI_BRIGHT_WHITE   "\x1b[97m"

// Background colors
#define ANSI_BG_BLACK       "\x1b[40m"
#define ANSI_BG_RED         "\x1b[41m"
#define ANSI_BG_GREEN       "\x1b[42m"
#define ANSI_BG_YELLOW      "\x1b[43m"
#define ANSI_BG_BLUE        "\x1b[44m"
#define ANSI_BG_MAGENTA     "\x1b[45m"
#define ANSI_BG_CYAN        "\x1b[46m"
#define ANSI_BG_WHITE       "\x1b[47m"

// Bright background colors
#define ANSI_BG_BRIGHT_BLACK   "\x1b[100m"
#define ANSI_BG_BRIGHT_RED     "\x1b[101m"
#define ANSI_BG_BRIGHT_GREEN   "\x1b[102m"
#define ANSI_BG_BRIGHT_YELLOW  "\x1b[103m"
#define ANSI_BG_BRIGHT_BLUE    "\x1b[104m"
#define ANSI_BG_BRIGHT_MAGENTA "\x1b[105m"
#define ANSI_BG_BRIGHT_CYAN    "\x1b[106m"
#define ANSI_BG_BRIGHT_WHITE   "\x1b[107m"

// Text styles (optional, often paired with colors)
#define ANSI_BOLD           "\x1b[1m"
#define ANSI_DIM            "\x1b[2m"
#define ANSI_ITALIC         "\x1b[3m"
#define ANSI_UNDERLINE      "\x1b[4m"

#define __MSG_HIGHLIGHT(color, msg) (color msg ANSI_RESET)

#define __INFO_MSG(msg)  ANSI_CYAN    ANSI_BOLD "[INFO]"  ANSI_RED ": " msg
#define __WARN_MSG(msg)  ANSI_YELLOW  ANSI_BOLD "[WARN]"  ANSI_RED ": " msg
#define __ERROR_MSG(msg) ANSI_RED     ANSI_BOLD "[ERROR]" ANSI_RED ": " msg
#define __FATAL_MSG(msg) ANSI_MAGENTA ANSI_BOLD "[FATAL]" ANSI_RED ": " msg

static inline LogFrame __logger_create_frame(Arena* arena);

#endif /* __LOGGER_PRIVATE_H__ */
