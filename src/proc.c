#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <time.h>
#include <sys/wait.h>

#include "proc.h"
#include "logger.h"

// 실제로 fork + execv로 자식 서비스 프로세스를 띄우는 내부 함수
static int proc_spawn(Service *svc) {
    if (access(svc->exec_path, X_OK) != 0) {
        perror("exec_path 접근 불가");
        return -1;
    }

    pid_t pid = fork();
    if (pid < 0) {
        perror("fork 실패");
        return -1;
    }

    if (pid == 0) {
        // === 자식 프로세스 ===
        char port_str[16];
        snprintf(port_str, sizeof(port_str), "%d", svc->port);
        setenv("SVC_PORT", port_str, 1);
        setenv("SVC_MODE", svc->mode, 1);

        // 셸을 거치지 않고 직접 실행 (명령 인젝션 원천 차단)
        char *args[] = { svc->exec_path, NULL };
        execv(svc->exec_path, args);
        _exit(127);
    }

    // === 부모(데몬) ===
    svc->pid = pid;
    svc->state = SVC_RUNNING;
    printf("[svc_daemon] 서비스 시작됨: %s (PID=%d, port=%d, mode=%s)\n",
           svc->name, (int)svc->pid, svc->port, svc->mode);
    fflush(stdout);
    log_event("PROC", "service=%s event=STARTED pid=%d port=%d mode=%s",
              svc->name, (int)svc->pid, svc->port, svc->mode);
    return 0;
}

int proc_start(Service *svc, char *err_code, size_t err_code_sz,
               char *err_msg, size_t err_msg_sz) {
    if (svc->state == SVC_RUNNING) {
        snprintf(err_code, err_code_sz, "ALREADY_RUNNING");
        snprintf(err_msg, err_msg_sz, "이미 실행 중인 서비스입니다");
        return -1;
    }
    if (svc->state == SVC_STOPPING) {
        snprintf(err_code, err_code_sz, "BUSY_STOPPING");
        snprintf(err_msg, err_msg_sz, "종료 처리 중인 서비스입니다");
        return -1;
    }

    svc->restarts = 0;
    svc->restart_pending = 0;

    if (proc_spawn(svc) != 0) {
        snprintf(err_code, err_code_sz, "SPAWN_FAILED");
        snprintf(err_msg, err_msg_sz, "서비스 실행 파일 시작에 실패했습니다");
        return -1;
    }
    return 0;
}

int proc_stop(Service *svc, char *err_code, size_t err_code_sz,
              char *err_msg, size_t err_msg_sz) {
    if (svc->state != SVC_RUNNING || svc->pid <= 0) {
        snprintf(err_code, err_code_sz, "NOT_RUNNING");
        snprintf(err_msg, err_msg_sz, "실행 중인 서비스가 아닙니다");
        return -1;
    }

    svc->state = SVC_STOPPING;
    svc->restart_pending = 0;

    printf("[svc_daemon] 서비스 중지 요청(SIGTERM): %s (PID=%d)\n",
           svc->name, (int)svc->pid);
    fflush(stdout);

    if (kill(svc->pid, SIGTERM) < 0) {
        perror("kill(SIGTERM) 실패");
    }
    return 0;
}

int proc_restart(Service *svc, char *err_code, size_t err_code_sz,
                 char *err_msg, size_t err_msg_sz) {
    if (svc->state == SVC_STOPPED || svc->state == SVC_FAILED) {
        return proc_start(svc, err_code, err_code_sz, err_msg, err_msg_sz);
    }
    if (svc->state == SVC_STOPPING) {
        snprintf(err_code, err_code_sz, "BUSY_STOPPING");
        snprintf(err_msg, err_msg_sz, "이미 종료 처리 중입니다");
        return -1;
    }

    svc->state = SVC_STOPPING;
    svc->restart_pending = 1;

    printf("[svc_daemon] 서비스 재시작 요청(SIGTERM 후 재기동): %s (PID=%d)\n",
           svc->name, (int)svc->pid);
    fflush(stdout);

    if (kill(svc->pid, SIGTERM) < 0) {
        perror("kill(SIGTERM) 실패");
    }
    return 0;
}

void proc_reap_children(Service *services, int count) {
    int status = 0;
    pid_t dead_pid;

    while ((dead_pid = waitpid(-1, &status, WNOHANG)) > 0) {
        Service *s = NULL;
        for (int i = 0; i < count; i++) {
            if (services[i].pid == dead_pid) {
                s = &services[i];
                break;
            }
        }
        if (!s) continue;

        char reason[64];
        if (WIFEXITED(status)) {
            snprintf(reason, sizeof(reason), "exit_code=%d", WEXITSTATUS(status));
        } else if (WIFSIGNALED(status)) {
            snprintf(reason, sizeof(reason), "signal=%d", WTERMSIG(status));
        } else {
            snprintf(reason, sizeof(reason), "unknown");
        }

        if (s->state == SVC_STOPPING) {
            if (s->restart_pending) {
                printf("[svc_daemon] 재시작을 위한 종료 완료(%s): %s → 재기동!\n",
                       reason, s->name);
                log_event("PROC", "service=%s event=RESTART_REAP reason=%s old_pid=%d",
                          s->name, reason, (int)dead_pid);
                s->pid = 0;
                s->restart_pending = 0;
                s->restarts = 0;
                if (proc_spawn(s) != 0) {
                    s->state = SVC_FAILED;
                }
            } else {
                printf("[svc_daemon] 사용자 중지 완료(%s): %s → STOPPED (재시작 안 함)\n",
                       reason, s->name);
                log_event("PROC", "service=%s event=STOPPED_BY_USER reason=%s old_pid=%d",
                          s->name, reason, (int)dead_pid);
                s->pid = 0;
                s->state = SVC_STOPPED;
            }
        } else if (s->state == SVC_RUNNING) {
            printf("[svc_daemon] 비정상 종료 감지(%s): %s (구 PID=%d)\n",
                   reason, s->name, (int)dead_pid);
            s->pid = 0;

            if (s->restarts < s->max_restarts) {
                s->restarts++;
                printf("[svc_daemon] 자동 재시작 시도 (%d/%d): %s\n",
                       s->restarts, s->max_restarts, s->name);
                log_event("PROC", "service=%s event=CRASH_AUTO_RESTART reason=%s old_pid=%d attempt=%d/%d",
                          s->name, reason, (int)dead_pid, s->restarts, s->max_restarts);
                if (proc_spawn(s) != 0) {
                    s->state = SVC_FAILED;
                }
            } else {
                printf("[svc_daemon] 최대 재시작 횟수(%d회) 초과 → FAILED: %s\n",
                       s->max_restarts, s->name);
                log_event("PROC", "service=%s event=FAILED_MAX_RESTARTS reason=%s old_pid=%d max=%d",
                          s->name, reason, (int)dead_pid, s->max_restarts);
                s->state = SVC_FAILED;
            }
        }
        fflush(stdout);
    }
}

void proc_stop_all(Service *services, int count) {
    int alive = 0;
    for (int i = 0; i < count; i++) {
        if ((services[i].state == SVC_RUNNING || services[i].state == SVC_STOPPING) &&
            services[i].pid > 0) {
            services[i].state = SVC_STOPPING;
            services[i].restart_pending = 0;
            kill(services[i].pid, SIGTERM);
            alive++;
        }
    }

    struct timespec ts = { 0, 100000000 }; // 100ms
    for (int tries = 0; tries < 10 && alive > 0; tries++) {
        proc_reap_children(services, count);
        alive = 0;
        for (int i = 0; i < count; i++) {
            if (services[i].pid > 0) alive++;
        }
        if (alive > 0) nanosleep(&ts, NULL);
    }

    for (int i = 0; i < count; i++) {
        if (services[i].pid > 0) {
            kill(services[i].pid, SIGKILL);
            waitpid(services[i].pid, NULL, 0);
            services[i].pid = 0;
            services[i].state = SVC_STOPPED;
        }
    }
}