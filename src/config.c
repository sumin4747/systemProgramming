#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <fcntl.h>      // open, O_RDONLY, O_WRONLY, O_CREAT, O_TRUNC
#include <unistd.h>     // read, write, close

#include "config.h"

const char *state_to_str(ServiceState st) {
    switch (st) {
        case SVC_STOPPED:  return "STOPPED";
        case SVC_RUNNING:  return "RUNNING";
        case SVC_STOPPING: return "STOPPING";
        case SVC_FAILED:   return "FAILED";
        default:           return "UNKNOWN";
    }
}

// 문자열 앞뒤 공백·줄바꿈 제거
static void trim(char *s) {
    char *start = s;
    while (*start && isspace((unsigned char)*start)) start++;
    if (start != s) memmove(s, start, strlen(start) + 1);

    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) {
        s[--len] = '\0';
    }
}

// 문자열이 온전한 정수인지 검사 (예: "8080abc" 같은 장난 차단)
static int parse_int_strict(const char *s, int *out) {
    if (!s || *s == '\0') return -1;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (*end != '\0') return -1;
    *out = (int)v;
    return 0;
}

int config_load(const char *path, Service *services, int max_services) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        perror("config open 실패");
        return -1;
    }

    char buf[8192];
    ssize_t total = 0;
    ssize_t n;
    while ((n = read(fd, buf + total, sizeof(buf) - 1 - (size_t)total)) > 0) {
        total += n;
        if ((size_t)total >= sizeof(buf) - 1) break;
    }
    close(fd);
    if (n < 0) {
        perror("config read 실패");
        return -1;
    }
    buf[total] = '\0';

    int count = 0;
    Service *cur = NULL;

    // 줄 단위로 파싱
    char *saveptr = NULL;
    char *line = strtok_r(buf, "\n", &saveptr);
    while (line) {
        trim(line);
        if (line[0] == '\0' || line[0] == '#') {
            line = strtok_r(NULL, "\n", &saveptr);
            continue;
        }

        // [서비스명] 섹션 시작
        if (line[0] == '[') {
            char *close_br = strchr(line, ']');
            if (close_br && count < max_services) {
                *close_br = '\0';
                cur = &services[count++];
                memset(cur, 0, sizeof(*cur));
                snprintf(cur->name, sizeof(cur->name), "%s", line + 1);
                cur->max_restarts = 3;
                cur->port = 8080;
                snprintf(cur->mode, sizeof(cur->mode), "normal");
                cur->state = SVC_STOPPED;
                cur->pid = 0;
            }
        } else if (cur != NULL) {
            // key=value 파싱
            char *eq = strchr(line, '=');
            if (eq) {
                *eq = '\0';
                char *key = line;
                char *val = eq + 1;
                trim(key);
                trim(val);

                if (strcmp(key, "exec") == 0) {
                    snprintf(cur->exec_path, sizeof(cur->exec_path), "%s", val);
                } else if (strcmp(key, "max_restarts") == 0) {
                    int v;
                    if (parse_int_strict(val, &v) == 0) cur->max_restarts = v;
                } else if (strcmp(key, "port") == 0) {
                    int v;
                    if (parse_int_strict(val, &v) == 0) cur->port = v;
                } else if (strcmp(key, "mode") == 0) {
                    snprintf(cur->mode, sizeof(cur->mode), "%s", val);
                }
            }
        }
        line = strtok_r(NULL, "\n", &saveptr);
    }

    return count;
}

static int write_all(int fd, const char *data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = write(fd, data + sent, len - sent);
        if (n < 0) return -1;
        sent += (size_t)n;
    }
    return 0;
}

int config_save(const char *path, const Service *services, int count) {
    char tmp_path[MAX_PATH_LEN + 16];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path);

    int fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) {
        perror("config_save open 실패");
        return -1;
    }

    for (int i = 0; i < count; i++) {
        char block[512];
        int len = snprintf(block, sizeof(block),
                           "[%s]\nexec=%s\nmax_restarts=%d\nport=%d\nmode=%s\n\n",
                           services[i].name,
                           services[i].exec_path,
                           services[i].max_restarts,
                           services[i].port,
                           services[i].mode);
        if (len < 0 || write_all(fd, block, (size_t)len) < 0) {
            close(fd);
            unlink(tmp_path);
            return -1;
        }
    }

    close(fd);

    // 임시 파일을 원본 파일로 원자적 교체!
    if (rename(tmp_path, path) < 0) {
        perror("config_save rename 실패");
        unlink(tmp_path);
        return -1;
    }
    return 0;
}

Service *config_find(Service *services, int count, const char *name) {
    for (int i = 0; i < count; i++) {
        if (strcmp(services[i].name, name) == 0) {
            return &services[i];
        }
    }
    return NULL;
}

int config_set_value(Service *svc, const char *key, const char *val,
                     char *err_code, size_t err_code_sz,
                     char *err_msg, size_t err_msg_sz) {
    // 1. exec 경로 변경은 보안 경계상 무조건 차단!
    if (strcmp(key, "exec") == 0) {
        snprintf(err_code, err_code_sz, "FORBIDDEN_KEY");
        snprintf(err_msg, err_msg_sz, "보안 정책상 exec 경로는 변경할 수 없습니다");
        return -1;
    }

    // 2. port 검증 (1024 ~ 65535)
    if (strcmp(key, "port") == 0) {
        int p = 0;
        if (parse_int_strict(val, &p) != 0 || p < 1024 || p > 65535) {
            snprintf(err_code, err_code_sz, "INVALID_VALUE");
            snprintf(err_msg, err_msg_sz, "port는 1024~65535 사이 정수여야 합니다");
            return -1;
        }
        svc->port = p;
        return 0;
    }

    // 3. mode 검증 (normal 또는 debug만 허용)
    if (strcmp(key, "mode") == 0) {
        if (strcmp(val, "normal") != 0 && strcmp(val, "debug") != 0) {
            snprintf(err_code, err_code_sz, "INVALID_VALUE");
            snprintf(err_msg, err_msg_sz, "mode는 normal 또는 debug만 허용됩니다");
            return -1;
        }
        snprintf(svc->mode, sizeof(svc->mode), "%s", val);
        return 0;
    }

    // 4. max_restarts 검증 (0 ~ 10)
    if (strcmp(key, "max_restarts") == 0) {
        int r = 0;
        if (parse_int_strict(val, &r) != 0 || r < 0 || r > 10) {
            snprintf(err_code, err_code_sz, "INVALID_VALUE");
            snprintf(err_msg, err_msg_sz, "max_restarts는 0~10 사이 정수여야 합니다");
            return -1;
        }
        svc->max_restarts = r;
        return 0;
    }

    // 5. 그 외 알 수 없는 키 차단
    snprintf(err_code, err_code_sz, "FORBIDDEN_KEY");
    snprintf(err_msg, err_msg_sz, "허용되지 않은 설정 키입니다 (허용: port, mode, max_restarts)");
    return -1;
}