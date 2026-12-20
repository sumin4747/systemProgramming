#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/un.h>

#include "common.h"

static void print_usage(const char *prog) {
    fprintf(stderr,
            "사용법: %s <명령> [인자...]\n"
            "  ping\n"
            "  list\n"
            "  status <service>\n"
            "  start <service>\n"
            "  stop <service>\n"
            "  restart <service>\n"
            "  config-get <service>\n"
            "  config-set <service> <key> <value>\n"
            "  logs [lines]\n",
            prog);
}

int main(int argc, char *argv[]) {
    if (argc < 2) {
        print_usage(argv[0]);
        return 1;
    }

    // 1. 명령어 조립: 첫 번째 인자는 대문자로 변환하고 '-'는 '_'로 바꿈
    // 예: config-set demo_ok port 9090 -> "CONFIG_SET demo_ok port 9090\n"
    char req[MAX_LINE];
    size_t pos = 0;

    for (size_t i = 0; argv[1][i] != '\0' && pos + 2 < sizeof(req); i++) {
        char c = argv[1][i];
        if (c == '-') c = '_';
        req[pos++] = (char)toupper((unsigned char)c);
    }

    for (int a = 2; a < argc; a++) {
        int written = snprintf(req + pos, sizeof(req) - pos, " %s", argv[a]);
        if (written < 0 || (size_t)written >= sizeof(req) - pos) {
            fprintf(stderr, "요청 문자열이 너무 깁니다.\n");
            return 1;
        }
        pos += (size_t)written;
    }

    if (pos + 2 >= sizeof(req)) {
        fprintf(stderr, "요청 문자열이 너무 깁니다.\n");
        return 1;
    }
    req[pos++] = '\n';
    req[pos] = '\0';

    // 2. UDS 소켓 연결
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        perror("socket 실패");
        return 1;
    }

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, SOCK_PATH, sizeof(addr.sun_path) - 1);

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("connect 실패 (svc_daemon이 실행 중인지 확인하세요)");
        close(fd);
        return 1;
    }

    // 3. 명령 전송
    if (write(fd, req, pos) < 0) {
        perror("write 실패");
        close(fd);
        return 1;
    }

    // 4. 데몬의 JSON 응답 읽어서 그대로 출력
    char resp[MAX_RESP];
    ssize_t n;
    while ((n = read(fd, resp, sizeof(resp) - 1)) > 0) {
        resp[n] = '\0';
        fputs(resp, stdout);
    }

    close(fd);
    return 0;
}