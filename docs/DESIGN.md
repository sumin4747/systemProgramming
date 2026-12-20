# AI 연동 가능한 경량 리눅스 서비스·설정 제어 관리자 설계서 (`svc_daemon` / `svcctl`)

## 1. 프로젝트 폴더 구조
```text
project/
├── Makefile                  # 전체 빌드 (bin/svc_daemon, bin/svcctl, bin/dummy_ok, bin/dummy_crash)
├── docs/
│   ├── DESIGN.md             # 본 설계 문서
│   ├── 석수민_user-scenario.md # 사용자 시나리오
│   ├── 석수민_spec.xlsx       # 요구사항·기능 명세·테스트 결과
│   └── 석수민_report.tex/.pdf # 최종 보고서
├── config/
│   └── services.conf         # 허용된 서비스 화이트리스트 및 설정 파일
├── run/
│   └── svc_daemon.sock       # UDS 소켓 파일 (권한 0600)
├── logs/
│   └── daemon.log            # 감사·운영 이력 로그 파일
├── bin/                      # 컴파일된 실행 파일 저장 디렉터리
├── tests/
│   └── verify_all.sh         # 전체 검증 자동화 스크립트
├── src/
│   ├── common.h              # 공통 상수, 상태 enum, 구조체 정의
│   ├── config.h / .c         # services.conf 파싱, 검증, 저장
│   ├── logger.h / .c         # open/write/close 기반 감사 로그 기록 및 조회
│   ├── proc.h / .c           # fork/execv/kill/waitpid 프로세스 생명주기 관리
│   ├── daemon.c              # 메인 관리 데몬 (poll + UDS + self-pipe, 요청 파싱·JSON 응답)
│   └── cli.c                 # 제어 CLI 프로그램 (svcctl)
├── dummy/
│   ├── dummy_ok.c            # 테스트용 정상 상주 서비스 (SIGTERM 정상 종료)
│   └── dummy_crash.c         # 테스트용 비정상 종료 서비스 (2초 뒤 exit(1))
└── ai_bridge/
    └── ai_ctl.py             # (5단계 확장) 자연어 → svcctl 명령 변환 어댑터
```

## 2. 설정 파일 규격 (`config/services.conf`)
```ini
[demo_ok]
exec=./bin/dummy_ok
max_restarts=3
port=8080
mode=normal

[demo_crash]
exec=./bin/dummy_crash
max_restarts=3
port=8081
mode=debug
```
### 보안 정책 (설정 변경 화이트리스트)
| 키 | `CONFIG_SET` 허용 여부 | 검증 규칙 |
|---|---|---|
| `exec` | **불가 (차단)** | 임의 실행 파일 실행 방지 (화이트리스트 보안 경계) |
| `port` | 허용 | 정수 `1024 ~ 65535` |
| `mode` | 허용 | `normal` 또는 `debug` |
| `max_restarts` | 허용 | 정수 `0 ~ 10` |

## 3. UDS 통신 프로토콜
- **전송 계층**: `AF_UNIX`, `SOCK_STREAM`, 소켓 경로 `run/svc_daemon.sock`, 권한 `chmod 0600`
- **요청 포맷**: 개행(`\n`)으로 끝나는 단일 라인 텍스트
  - `PING`
  - `LIST`
  - `STATUS <service>`
  - `START <service>`
  - `STOP <service>`
  - `RESTART <service>`
  - `CONFIG_GET <service>`
  - `CONFIG_SET <service> <key> <value>`
  - `LOGS <lines>`
- **응답 포맷**: 개행(`\n`)으로 끝나는 단일 라인 JSON
  - 성공 예시: `{"ok":true,"cmd":"STATUS","service":"demo_ok","state":"RUNNING","pid":12345,"restarts":0,"max_restarts":3,"port":8080,"mode":"normal"}`
  - 실패 예시: `{"ok":false,"error":"FORBIDDEN_SERVICE","message":"unregistered service"}`
- **요청자 식별**: `getsockopt(client_fd, SOL_SOCKET, SO_PEERCRED, ...)`로 커널 검증 `uid`/`pid`를 추출해 감사 로그에 기록

## 4. 서비스 상태 머신 (State Machine)
```text
STOPPED  ──(START)──▶  RUNNING
RUNNING  ──(STOP)───▶  STOPPING ──(자식 종료 회수)──▶ STOPPED (자동 재시작 안 함)
RUNNING  ──(RESTART)─▶ STOPPING(restart_pending=1) ──(종료 회수)──▶ START ──▶ RUNNING
RUNNING  ──(예기치 않은 종료 & restarts < max_restarts)──▶ restarts++ & 자동 재시작 ──▶ RUNNING
RUNNING  ──(예기치 않은 종료 & restarts >= max_restarts)──▶ FAILED (자동 재시작 중단)
FAILED   ──(START)──▶  restarts=0 초기화 후 RUNNING
```

## 5. 동시성 및 시그널 처리 아키텍처
- 메인 루프는 `poll()`로 **① UDS 리슨 소켓 `fd`**과 **② `self-pipe` 읽기 끝 `fd`**를 동시에 감시
- `SIGCHLD` 핸들러는 async-signal-safe한 `write(sig_pipe[1], "c", 1)`만 수행 후 즉시 복귀
- `SIGINT`/`SIGTERM` 수신 시 데몬 종료 플래그를 세우고, 실행 중인 자식 서비스 정리 및 소켓 파일(`unlink`) 제거 후 정상 종료

## 6. 감사 로그 형식 (`logs/daemon.log`)
- 저수준 시스템 콜(`open(..., O_WRONLY | O_CREAT | O_APPEND, 0600)`, `write`, `close`) 사용
- 포맷: `[YYYY-MM-DD HH:MM:SS] [EVENT] [uid=... pid=...] [service=...] detail...`
