#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <time.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>

#include "common.h"
#include "logger.h"

static void write_all(int fd, const char *data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = write(fd, data + sent, len - sent);
        if (n <= 0) break;
        sent += (size_t)n;
    }
}

void log_event(const char *category, const char *fmt, ...) {
    mkdir("logs", 0700);

    // 현재 시각 문자열 생성
    time_t now = time(NULL);
    struct tm tm_now;
    localtime_r(&now, &tm_now);
    char ts[32];
    strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tm_now);

    // 가변 인자 메시지 포맷
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    char line[640];
    int len = snprintf(line, sizeof(line), "[%s] [%s] %s\n", ts, category, msg);
    if (len <= 0) return;

    // O_APPEND: 항상 파일 끝에만 안전하게 추가 / 0600: 소유자 외 접근 차단
    int fd = open(LOG_PATH, O_WRONLY | O_CREAT | O_APPEND, 0600);
    if (fd < 0) return;

    write_all(fd, line, (size_t)len);
    close(fd);
}

// JSON 문자열 안에서 따옴표(")와 백슬래시(\)를 안전하게 이스케이프
static size_t append_json_escaped(char *dst, size_t dst_sz, size_t pos, const char *src) {
    for (size_t i = 0; src[i] != '\0'; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c == '"' || c == '\\') {
            if (pos + 2 >= dst_sz) break;
            dst[pos++] = '\\';
            dst[pos++] = (char)c;
        } else if (c >= 0x20) {
            if (pos + 1 >= dst_sz) break;
            dst[pos++] = (char)c;
        }
    }
    return pos;
}

void log_format_tail_json(const char *path, int max_lines, char *out, size_t out_sz) {
    if (max_lines < 1) max_lines = 10;
    if (max_lines > 50) max_lines = 50;

    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        snprintf(out, out_sz, "{\"ok\":true,\"cmd\":\"LOGS\",\"count\":0,\"lines\":[]}\n");
        return;
    }

    // 파일 끝쪽 최대 8KB만 읽기 (lseek 활용)
    char buf[8192];
    off_t fsize = lseek(fd, 0, SEEK_END);
    if (fsize > (off_t)(sizeof(buf) - 1)) {
        lseek(fd, fsize - (off_t)(sizeof(buf) - 1), SEEK_SET);
    } else {
        lseek(fd, 0, SEEK_SET);
    }

    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) {
        snprintf(out, out_sz, "{\"ok\":true,\"cmd\":\"LOGS\",\"count\":0,\"lines\":[]}\n");
        return;
    }
    buf[n] = '\0';

    // 줄 단위로 포인터 수집
    char *lines[256];
    int total = 0;
    char *p = buf;
    while (*p && total < 256) {
        char *nl = strchr(p, '\n');
        if (nl) *nl = '\0';
        if (*p != '\0') lines[total++] = p;
        if (!nl) break;
        p = nl + 1;
    }

    int start = (total > max_lines) ? (total - max_lines) : 0;
    int shown = 0;

    size_t pos = (size_t)snprintf(out, out_sz, "{\"ok\":true,\"cmd\":\"LOGS\",\"lines\":[");
    for (int i = start; i < total; i++) {
        // 응답 버퍼 여유 공간 확보 (마지막 "]}\n" + 안전 마진)
        if (pos + 32 >= out_sz) break;
        if (shown > 0) out[pos++] = ',';
        out[pos++] = '"';
        pos = append_json_escaped(out, out_sz - 16, pos, lines[i]);
        out[pos++] = '"';
        shown++;
    }
    snprintf(out + pos, out_sz - pos, "],\"count\":%d}\n", shown);
}