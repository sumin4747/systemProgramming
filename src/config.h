#ifndef CONFIG_H
#define CONFIG_H

#include <stddef.h>
#include "common.h"

// 상태 enum을 문자열("STOPPED", "RUNNING" 등)로 변환
const char *state_to_str(ServiceState st);

// services.conf 읽기 (반환값: 로드된 서비스 개수, 실패 시 -1)
int config_load(const char *path, Service *services, int max_services);

// services.conf 원자적 저장 (.tmp 작성 후 rename)
int config_save(const char *path, const Service *services, int count);

// 이름으로 등록된 서비스 찾기 (없으면 NULL → 화이트리스트 차단!)
Service *config_find(Service *services, int count, const char *name);

// 보안 정책 검증 후 설정 변경 (성공 0, 차단/실패 -1)
int config_set_value(Service *svc, const char *key, const char *val,
                     char *err_code, size_t err_code_sz,
                     char *err_msg, size_t err_msg_sz);

#endif