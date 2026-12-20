#ifndef LOGGER_H
#define LOGGER_H

#include <stddef.h>

// logs/daemon.log에 [시각] [카테고리] 메시지 기록 (open/write/close, O_APPEND)
void log_event(const char *category, const char *fmt, ...);

// 최근 max_lines줄을 읽어 JSON 응답 문자열로 생성
void log_format_tail_json(const char *path, int max_lines, char *out, size_t out_sz);

#endif