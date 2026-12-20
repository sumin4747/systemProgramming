#ifndef PROC_H
#define PROC_H

#include <stddef.h>
#include "common.h"

// 서비스 시작 (STOPPED 또는 FAILED 상태에서만 가능)
int proc_start(Service *svc, char *err_code, size_t err_code_sz,
               char *err_msg, size_t err_msg_sz);

// 서비스 정상 중지 요청 (SIGTERM 전송, 상태 -> STOPPING)
int proc_stop(Service *svc, char *err_code, size_t err_code_sz,
              char *err_msg, size_t err_msg_sz);

// 서비스 재시작 요청
int proc_restart(Service *svc, char *err_code, size_t err_code_sz,
                 char *err_msg, size_t err_msg_sz);

// 종료된 자식 프로세스 전부 회수(waitpid WNOHANG) + 상태 머신에 따라 자동 재시작/중지 처리
void proc_reap_children(Service *services, int count);

// 데몬 종료 시 살아있는 모든 자식 서비스 정리
void proc_stop_all(Service *services, int count);

#endif