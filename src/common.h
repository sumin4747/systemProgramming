#ifndef COMMON_H
#define COMMON_H

#include <sys/types.h>

#define SOCK_PATH    "run/svc_daemon.sock"
#define CONFIG_PATH  "config/services.conf"
#define LOG_PATH     "logs/daemon.log"

#define MAX_SERVICES 32
#define MAX_NAME     64
#define MAX_PATH_LEN 256
#define MAX_LINE     1024
#define MAX_RESP     4096

// 서비스 상태 머신 (4가지 상태)
typedef enum {
    SVC_STOPPED = 0,
    SVC_RUNNING,
    SVC_STOPPING,
    SVC_FAILED
} ServiceState;

// services.conf에 등록된 서비스 1개의 정보
typedef struct {
    char name[MAX_NAME];
    char exec_path[MAX_PATH_LEN];
    int  max_restarts;
    int  port;
    char mode[32];

    // 실행 중 상태 정보 (M3~M4에서 사용)
    ServiceState state;
    pid_t pid;
    int   restarts;
    int   restart_pending; // RESTART 명령으로 중지 중일 때 1
} Service;

#endif