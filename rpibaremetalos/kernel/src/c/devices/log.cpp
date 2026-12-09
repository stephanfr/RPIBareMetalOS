// Copyright 2023 Stephan Friedl. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "devices/log.h"

#include <stdarg.h>

#include <minimalcstdlib.h>
#include <minimalstdio.h>

#include <string.h>

#include "devices/std_streams.h"

#define MAX_MODIFIED_FORMAT_LENGTH 256

constexpr const char *LogLevelNames[] = {
    "FATAL   ",
    "ERROR   ",
    "WARNING ",
    "INFO    ",
    "DEBUG_1 ",
    "DEBUG_2 ",
    "DEBUG_3 ",
    "TRACE",
    "ALL"};

//
//  Global Static to set the global log level and its mutator
//

static LogLevel __current_log_level = LogLevel::INFO;

void SetLogLevel(LogLevel new_level)
{
    __current_log_level = new_level;
}

//
//  Functions to output logging at the specified level, filtered by the global level
//

namespace
{
    //  A line is written in one piece, so lines logged at once on other cores stay whole; a longer one goes out in
    //      pieces this size.

    struct LogLine
    {
        char text[256];
        size_t length = 0;

        void Flush()
        {
            if (length > 0)
            {
                WriteStdout(text, length);
                length = 0;
            }
        }
    };

    void AppendToLine(char c, void *line)
    {
        LogLine &log_line = *static_cast<LogLine *>(line);

        if (log_line.length == sizeof(log_line.text))
        {
            log_line.Flush();
        }

        log_line.text[log_line.length++] = c;
    }
} // namespace

void __LogInternal(LogLevel log_level, const char *filename, int line_number, const char* function, const char *format, ...)
{
    if (log_level > __current_log_level)
    {
        return;
    }

    if (log_level == LogLevel::FATAL)
    {
        UseEL2Console();
    }

    char line_num_buffer[24];
    char modified_format[MAX_MODIFIED_FORMAT_LENGTH + 1];

    const char *level_literal = LogLevelNames[static_cast<uint32_t>(log_level)];

    itoa(line_number, line_num_buffer, 10);
    char *filename_without_path = strrchr(filename, '/');

    const char* final_filename = (filename_without_path != NULL) ? ++filename_without_path : filename;

    uint32_t current_length = 0;

    current_length += strlcpy(modified_format, level_literal, MAX_MODIFIED_FORMAT_LENGTH - current_length);
    current_length += strlcpy(modified_format + current_length, " ", MAX_MODIFIED_FORMAT_LENGTH - current_length);
    current_length += strlcpy(modified_format + current_length, final_filename, MAX_MODIFIED_FORMAT_LENGTH - current_length);
    current_length += strlcpy(modified_format + current_length, ":", MAX_MODIFIED_FORMAT_LENGTH - current_length);
    current_length += strlcpy(modified_format + current_length, line_num_buffer, MAX_MODIFIED_FORMAT_LENGTH - current_length);
    current_length += strlcpy(modified_format + current_length, ":", MAX_MODIFIED_FORMAT_LENGTH - current_length);
    current_length += strlcpy(modified_format + current_length, function, MAX_MODIFIED_FORMAT_LENGTH - current_length);
    current_length += strlcpy(modified_format + current_length, " - ", MAX_MODIFIED_FORMAT_LENGTH - current_length);
    strlcpy(modified_format + current_length, format, MAX_MODIFIED_FORMAT_LENGTH - current_length);

    LogLine line;
    va_list args;
    va_start(args, format);
    vfctprintf(&AppendToLine, &line, modified_format, args);
    va_end(args);
    line.Flush();
}


void __LogWithoutLineNumberInternal(LogLevel log_level, const char *filename, const char* function, const char *format, ...)
{
    if (log_level > __current_log_level)
    {
        return;
    }

    if (log_level == LogLevel::FATAL)
    {
        UseEL2Console();
    }

    char modified_format[MAX_MODIFIED_FORMAT_LENGTH + 1];

    const char *level_literal = LogLevelNames[static_cast<uint32_t>(log_level)];

    char *filename_without_path = strrchr(filename, '/');

    const char* final_filename = (filename_without_path != NULL) ? ++filename_without_path : filename;

    uint32_t current_length = 0;

    current_length += strlcpy(modified_format, level_literal, MAX_MODIFIED_FORMAT_LENGTH - current_length);
    current_length += strlcpy(modified_format + current_length, " ", MAX_MODIFIED_FORMAT_LENGTH - current_length);
    current_length += strlcpy(modified_format + current_length, final_filename, MAX_MODIFIED_FORMAT_LENGTH - current_length);
    current_length += strlcpy(modified_format + current_length, ":", MAX_MODIFIED_FORMAT_LENGTH - current_length);
    current_length += strlcpy(modified_format + current_length, function, MAX_MODIFIED_FORMAT_LENGTH - current_length);
    current_length += strlcpy(modified_format + current_length, " - ", MAX_MODIFIED_FORMAT_LENGTH - current_length);
    strlcpy(modified_format + current_length, format, MAX_MODIFIED_FORMAT_LENGTH - current_length);

    LogLine line;
    va_list args;
    va_start(args, format);
    vfctprintf(&AppendToLine, &line, modified_format, args);
    va_end(args);
    line.Flush();
}
