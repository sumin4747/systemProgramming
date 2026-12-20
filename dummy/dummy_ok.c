#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <signal.h>

static volatile sig_atomic_t running = 1;

static void on_stop(int signo) {
    (void)signo;
    running = 0; // SIGTERM을 받으면 루프를 멈추도록 깃발 내리기
}

int main(void) {
    struct sigaction sa;
    sa.sa_handler = on_stop;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);

    // 데몬이 환경변수로 넘겨준 설정값 읽기 (없으면 기본값 사용)
    const char *port = getenv("SVC_PORT");
    const char *mode = getenv("SVC_MODE");
    if (!port) port = "8080";
    if (!mode) mode = "normal";

    printf("[dummy_ok] 시작됨 (PID=%d, port=%s, mode=%s)\n", getpid(), port, mode);
    fflush(stdout); // 버퍼에 쌓아두지 않고 즉시 출력!

    while (running) {
        sleep(1);
    }

    printf("[dummy_ok] 종료 신호 수신 — 정상 종료합니다 (PID=%d)\n", getpid());
    fflush(stdout);
    return 0; // 정상 종료 코드 0
}