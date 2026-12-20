#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>

#include "common.h"
#include "config.h"
#include "proc.h"
#include "logger.h"

static volatile sig_atomic_t g_running = 1;
static int g_sig_pipe[2] = { -1, -1 };

static Service g_services[MAX_SERVICES];
static int g_service_count = 0;

static void on_sigchld(int signo) {
    (void)signo;
    int saved_errno = errno;
    char b = 'c';
    ssize_t r = write(g_sig_pipe[1], &b, 1);
    (void)r;
    errno = saved_errno;
}

static void on_term_signal(int signo) {
    (void)signo;
    g_running = 0;
    int saved_errno = errno;
    char b = 't';
    ssize_t r = write(g_sig_pipe[1], &b, 1);
    (void)r;
    errno = saved_errno;
}

static void format_status_json(const Service *s, const char *cmd, char *resp, size_t sz) {
    snprintf(resp, sz,
             "{\"ok\":true,\"cmd\":\"%s\",\"service\":\"%s\",\"state\":\"%s\","
             "\"pid\":%d,\"restarts\":%d,\"max_restarts\":%d,\"port\":%d,\"mode\":\"%s\"}\n",
             cmd, s->name, state_to_str(s->state), (int)s->pid,
             s->restarts, s->max_restarts, s->port, s->mode);
}

static void handle_client(int client_fd) {
    struct ucred cred;
    socklen_t len = sizeof(cred);
    uid_t client_uid = (uid_t)-1;
    pid_t client_pid = -1;
    if (getsockopt(client_fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) == 0) {
        client_uid = cred.uid;
        client_pid = cred.pid;
    }

    char req[MAX_LINE];
    ssize_t n = read(client_fd, req, sizeof(req) - 1);
    if (n <= 0) return;
    req[n] = '\0';
    while (n > 0 && (req[n - 1] == '\n' || req[n - 1] == '\r')) {
        req[--n] = '\0';
    }

    printf("[svc_daemon] 요청 (uid=%d, pid=%d): \"%s\"\n",
           (int)client_uid, (int)client_pid, req);
    fflush(stdout);

    char cmd[32] = {0}, arg1[128] = {0}, arg2[128] = {0}, arg3[128] = {0};
    int argc = sscanf(req, "%31s %127s %127s %127s", cmd, arg1, arg2, arg3);

    char resp[MAX_RESP];

    if (argc < 1) {
        snprintf(resp, sizeof(resp),
                 "{\"ok\":false,\"error\":\"EMPTY_CMD\",\"message\":\"빈 명령입니다\"}\n");
    } else if (strcmp(cmd, "PING") == 0) {
        snprintf(resp, sizeof(resp),
                 "{\"ok\":true,\"cmd\":\"PING\",\"message\":\"PONG\"}\n");
    } else if (strcmp(cmd, "LIST") == 0) {
        size_t pos = (size_t)snprintf(resp, sizeof(resp),
                                      "{\"ok\":true,\"cmd\":\"LIST\",\"services\":[");
        for (int i = 0; i < g_service_count; i++) {
            Service *s = &g_services[i];
            pos += (size_t)snprintf(resp + pos, sizeof(resp) - pos,
                                    "%s{\"name\":\"%s\",\"state\":\"%s\",\"pid\":%d,\"restarts\":%d,\"port\":%d,\"mode\":\"%s\"}",
                                    (i > 0 ? "," : ""),
                                    s->name, state_to_str(s->state), (int)s->pid,
                                    s->restarts, s->port, s->mode);
        }
        snprintf(resp + pos, sizeof(resp) - pos, "]}\n");
    } else if (strcmp(cmd, "STATUS") == 0) {
        if (argc < 2) {
            snprintf(resp, sizeof(resp),
                     "{\"ok\":false,\"error\":\"INVALID_ARGS\",\"message\":\"사용법: status <service>\"}\n");
        } else {
            Service *s = config_find(g_services, g_service_count, arg1);
            if (!s) {
                snprintf(resp, sizeof(resp),
                         "{\"ok\":false,\"error\":\"FORBIDDEN_SERVICE\",\"message\":\"등록되지 않은 서비스입니다\"}\n");
            } else {
                format_status_json(s, "STATUS", resp, sizeof(resp));
            }
        }
    } else if (strcmp(cmd, "START") == 0) {
        if (argc < 2) {
            snprintf(resp, sizeof(resp),
                     "{\"ok\":false,\"error\":\"INVALID_ARGS\",\"message\":\"사용법: start <service>\"}\n");
        } else {
            Service *s = config_find(g_services, g_service_count, arg1);
            if (!s) {
                snprintf(resp, sizeof(resp),
                         "{\"ok\":false,\"error\":\"FORBIDDEN_SERVICE\",\"message\":\"등록되지 않은 서비스입니다\"}\n");
            } else {
                char ec[64], em[256];
                if (proc_start(s, ec, sizeof(ec), em, sizeof(em)) != 0) {
                    snprintf(resp, sizeof(resp),
                             "{\"ok\":false,\"error\":\"%s\",\"message\":\"%s\"}\n", ec, em);
                } else {
                    format_status_json(s, "START", resp, sizeof(resp));
                }
            }
        }
    } else if (strcmp(cmd, "STOP") == 0) {
        if (argc < 2) {
            snprintf(resp, sizeof(resp),
                     "{\"ok\":false,\"error\":\"INVALID_ARGS\",\"message\":\"사용법: stop <service>\"}\n");
        } else {
            Service *s = config_find(g_services, g_service_count, arg1);
            if (!s) {
                snprintf(resp, sizeof(resp),
                         "{\"ok\":false,\"error\":\"FORBIDDEN_SERVICE\",\"message\":\"등록되지 않은 서비스입니다\"}\n");
            } else {
                char ec[64], em[256];
                if (proc_stop(s, ec, sizeof(ec), em, sizeof(em)) != 0) {
                    snprintf(resp, sizeof(resp),
                             "{\"ok\":false,\"error\":\"%s\",\"message\":\"%s\"}\n", ec, em);
                } else {
                    format_status_json(s, "STOP", resp, sizeof(resp));
                }
            }
        }
    } else if (strcmp(cmd, "RESTART") == 0) {
        if (argc < 2) {
            snprintf(resp, sizeof(resp),
                     "{\"ok\":false,\"error\":\"INVALID_ARGS\",\"message\":\"사용법: restart <service>\"}\n");
        } else {
            Service *s = config_find(g_services, g_service_count, arg1);
            if (!s) {
                snprintf(resp, sizeof(resp),
                         "{\"ok\":false,\"error\":\"FORBIDDEN_SERVICE\",\"message\":\"등록되지 않은 서비스입니다\"}\n");
            } else {
                char ec[64], em[256];
                if (proc_restart(s, ec, sizeof(ec), em, sizeof(em)) != 0) {
                    snprintf(resp, sizeof(resp),
                             "{\"ok\":false,\"error\":\"%s\",\"message\":\"%s\"}\n", ec, em);
                } else {
                    format_status_json(s, "RESTART", resp, sizeof(resp));
                }
            }
        }
    } else if (strcmp(cmd, "CONFIG_GET") == 0) {
        if (argc < 2) {
            snprintf(resp, sizeof(resp),
                     "{\"ok\":false,\"error\":\"INVALID_ARGS\",\"message\":\"사용법: config-get <service>\"}\n");
        } else {
            Service *s = config_find(g_services, g_service_count, arg1);
            if (!s) {
                snprintf(resp, sizeof(resp),
                         "{\"ok\":false,\"error\":\"FORBIDDEN_SERVICE\",\"message\":\"등록되지 않은 서비스입니다\"}\n");
            } else {
                snprintf(resp, sizeof(resp),
                         "{\"ok\":true,\"cmd\":\"CONFIG_GET\",\"service\":\"%s\","
                         "\"exec\":\"%s\",\"port\":%d,\"mode\":\"%s\",\"max_restarts\":%d}\n",
                         s->name, s->exec_path, s->port, s->mode, s->max_restarts);
            }
        }
    } else if (strcmp(cmd, "CONFIG_SET") == 0) {
        if (argc < 4) {
            snprintf(resp, sizeof(resp),
                     "{\"ok\":false,\"error\":\"INVALID_ARGS\",\"message\":\"사용법: config-set <service> <key> <value>\"}\n");
        } else {
            Service *s = config_find(g_services, g_service_count, arg1);
            if (!s) {
                snprintf(resp, sizeof(resp),
                         "{\"ok\":false,\"error\":\"FORBIDDEN_SERVICE\",\"message\":\"등록되지 않은 서비스입니다\"}\n");
            } else {
                char ec[64], em[256];
                if (config_set_value(s, arg2, arg3, ec, sizeof(ec), em, sizeof(em)) != 0) {
                    snprintf(resp, sizeof(resp),
                             "{\"ok\":false,\"error\":\"%s\",\"message\":\"%s\"}\n", ec, em);
                } else if (config_save(CONFIG_PATH, g_services, g_service_count) != 0) {
                    snprintf(resp, sizeof(resp),
                             "{\"ok\":false,\"error\":\"SAVE_FAILED\",\"message\":\"설정 파일 저장에 실패했습니다\"}\n");
                } else {
                    snprintf(resp, sizeof(resp),
                             "{\"ok\":true,\"cmd\":\"CONFIG_SET\",\"service\":\"%s\","
                             "\"key\":\"%s\",\"value\":\"%s\"}\n",
                             s->name, arg2, arg3);
                }
            }
        }
    } else if (strcmp(cmd, "LOGS") == 0) {
        int lines = (argc >= 2) ? atoi(arg1) : 10;
        log_format_tail_json(LOG_PATH, lines, resp, sizeof(resp));
    } else {
        snprintf(resp, sizeof(resp),
                 "{\"ok\":false,\"error\":\"UNKNOWN_CMD\",\"message\":\"아직 지원하지 않거나 잘못된 명령입니다\"}\n");
    }

    // 모든 제어 요청(성공 및 보안 차단 포함)을 감사 로그에 기록
    int is_ok = (strstr(resp, "\"ok\":true") != NULL);
    log_event("REQ", "uid=%d pid=%d cmd=\"%s\" result=%s",
              (int)client_uid, (int)client_pid, req, is_ok ? "OK" : "DENIED_OR_ERR");

    if (write(client_fd, resp, strlen(resp)) < 0) {
        perror("write 실패");
    }
}

int main(void) {
    if (pipe2(g_sig_pipe, O_NONBLOCK | O_CLOEXEC) < 0) {
        perror("pipe2 실패");
        return 1;
    }

    struct sigaction sa_chld;
    sa_chld.sa_handler = on_sigchld;
    sigemptyset(&sa_chld.sa_mask);
    sa_chld.sa_flags = SA_NOCLDSTOP;
    sigaction(SIGCHLD, &sa_chld, NULL);

    struct sigaction sa_term;
    sa_term.sa_handler = on_term_signal;
    sigemptyset(&sa_term.sa_mask);
    sa_term.sa_flags = 0;
    sigaction(SIGINT, &sa_term, NULL);
    sigaction(SIGTERM, &sa_term, NULL);

    g_service_count = config_load(CONFIG_PATH, g_services, MAX_SERVICES);
    if (g_service_count < 0) {
        fprintf(stderr, "[svc_daemon] 설정 파일(%s) 로드 실패\n", CONFIG_PATH);
        return 1;
    }
    printf("[svc_daemon] 설정 로드 완료: %d개 서비스 등록됨\n", g_service_count);

    mkdir("run", 0700);
    int server_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (server_fd < 0) {
        perror("socket 실패");
        return 1;
    }

    unlink(SOCK_PATH);

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, SOCK_PATH, sizeof(addr.sun_path) - 1);

    if (bind(server_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind 실패");
        close(server_fd);
        return 1;
    }
    chmod(SOCK_PATH, 0600);

    if (listen(server_fd, 16) < 0) {
        perror("listen 실패");
        close(server_fd);
        unlink(SOCK_PATH);
        return 1;
    }

    printf("[svc_daemon] 시작됨 (PID=%d, 소켓=%s)\n", getpid(), SOCK_PATH);
    fflush(stdout);
    log_event("DAEMON", "event=STARTED pid=%d services=%d", (int)getpid(), g_service_count);

    struct pollfd fds[2];
    fds[0].fd = server_fd;
    fds[0].events = POLLIN;
    fds[1].fd = g_sig_pipe[0];
    fds[1].events = POLLIN;

    while (g_running) {
        int ret = poll(fds, 2, -1);
        if (ret < 0) {
            if (errno == EINTR) continue;
            perror("poll 실패");
            break;
        }

        if (fds[1].revents & POLLIN) {
            char drain[64];
            while (read(g_sig_pipe[0], drain, sizeof(drain)) > 0) {}
            proc_reap_children(g_services, g_service_count);
        }

        if (g_running && (fds[0].revents & POLLIN)) {
            int client_fd = accept4(server_fd, NULL, NULL, SOCK_CLOEXEC);
            if (client_fd < 0) {
                if (errno == EINTR) continue;
                perror("accept4 실패");
                continue;
            }
            handle_client(client_fd);
            close(client_fd);
        }
    }

    printf("\n[svc_daemon] 종료 신호 수신 — 모든 자식 서비스 및 소켓을 정리합니다.\n");
    proc_stop_all(g_services, g_service_count);
    close(server_fd);
    close(g_sig_pipe[0]);
    close(g_sig_pipe[1]);
    log_event("DAEMON", "event=STOPPED pid=%d", (int)getpid());
    unlink(SOCK_PATH);
    return 0;
}