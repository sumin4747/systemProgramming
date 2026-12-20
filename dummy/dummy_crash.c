#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

int main(void) {
    printf("[dummy_crash] 시작됨 (PID=%d) — 2초 뒤 비정상 종료합니다!\n", getpid());
    fflush(stdout);

    sleep(2);

    printf("[dummy_crash] 오류 발생으로 비정상 종료! (exit code=1)\n");
    fflush(stdout);
    return 1; // 0이 아닌 종료 코드 = 에러/비정상 종료!
}