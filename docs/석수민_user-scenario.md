# 사용자 시나리오 — svc_daemon / svcctl

팀명: 석수민 · 시스템프로그래밍(캡스톤디자인) 텀프로젝트

## 1. 사용자와 목표
| 사용자 | 설명 | 목표 |
|---|---|---|
| 운영자 | 리눅스 서버에서 서비스를 관리하는 사람 | 명령 한 줄로 서비스를 켜고 끄고 설정을 바꾸며, 장애가 나도 서비스가 자동으로 복구되길 원함 |
| AI 에이전트 | 자연어 요청을 받아 운영 명령을 대신 실행하는 프로그램(`ai_ctl.py`) | 셸 권한 없이 허용된 명령만 실행 |
| 공격자(가상) | 소켓이나 AI에 위험한 요청을 보내는 사람 | 임의 프로그램 실행, 설정 변조 — 시스템이 막아야 함 |

## 2. 요구사항
| ID | 구분 | 요구사항 | 확인 방법 |
|---|---|---|---|
| R1 | 기능 | 화이트리스트(`services.conf`)에 등록된 서비스만 시작·중지·재시작한다 | T04, T09, T11 |
| R2 | 기능 | 서비스가 예기치 않게 종료되면 `max_restarts`회까지 자동 재시작하고, 넘으면 FAILED로 멈춘다 | T08, T22 |
| R3 | 기능 | 사용자가 STOP한 서비스는 자동 재시작하지 않는다 | T09 |
| R4 | 기능 | `port`, `mode`, `max_restarts`를 실행 중에 바꾸고 파일에 저장하며, 재시작 시 반영한다 | T06, T07 |
| R5 | 보안 | `exec` 경로 변경과 범위를 벗어난 값은 거부한다 | T12~T15 |
| R6 | 보안 | 제어 소켓과 감사 로그는 소유자만 접근할 수 있다(0600) | T01, T18 |
| R7 | 보안 | 모든 요청을 요청자 uid/pid와 함께 감사 로그에 남긴다 | T18, T24 |
| R8 | 확장 | 자연어 요청을 `svcctl` 명령으로만 바꿔 실행하고, 위험한 요청은 어댑터와 데몬에서 두 번 막는다 | T19~T21 |
| R9 | 안정성 | 데몬이 종료 신호를 받으면 자식 서비스를 정리하고 소켓 파일을 지운다 | T25 |

## 3. 유스케이스 다이어그램
```mermaid
flowchart LR
    OP([운영자])
    AI([AI 에이전트])
    ATK([공격자])
    subgraph SYS[svc_daemon]
        UC1(서비스 목록·상태 조회)
        UC2(서비스 시작·중지·재시작)
        UC3(설정 조회·변경)
        UC4(감사 로그 조회)
        UC5(장애 자동 복구)
        UC6(위험 요청 차단)
    end
    OP --> UC1
    OP --> UC2
    OP --> UC3
    OP --> UC4
    AI --> UC1
    AI --> UC2
    AI --> UC3
    ATK -.-> UC6
    UC2 -.->|include| UC5
    UC3 -.->|include| UC6
```

## 4. 시나리오 1 — 설정 변경 후 재시작 (정상 흐름)
**전제**: 데몬이 실행 중이고 `demo_ok`는 STOPPED 상태다.

1. 운영자가 `svcctl start demo_ok`를 실행한다.
2. 데몬이 화이트리스트를 확인하고 `fork` → `execv`로 `dummy_ok`를 실행한다. 응답: `"state":"RUNNING","pid":557`.
3. 운영자가 `svcctl config-set demo_ok port 9090`을 실행한다.
4. 데몬이 값(1024~65535)을 검증하고 `services.conf.tmp`에 쓴 뒤 `rename`으로 원자적으로 저장한다.
5. 운영자가 `svcctl restart demo_ok`를 실행한다. 데몬은 `restart_pending=1`로 표시하고 SIGTERM을 보낸다.
6. 자식이 종료되면 SIGCHLD → self-pipe → `poll()`이 깨어나 `waitpid`로 회수하고, 재시작 표시를 보고 새 설정으로 다시 실행한다.
7. `svcctl status demo_ok` 결과: 새 PID(576), `"port":9090`.

**결과**: 서비스가 새 설정으로 동작하고, 모든 요청이 `logs/daemon.log`에 uid/pid와 함께 남는다.

```mermaid
sequenceDiagram
    actor OP as 운영자
    participant CLI as svcctl
    participant D as svc_daemon
    participant C as dummy_ok
    OP->>CLI: restart demo_ok
    CLI->>D: RESTART demo_ok (UDS)
    D->>D: SO_PEERCRED로 uid/pid 확인
    D->>C: kill(SIGTERM)
    D-->>CLI: {"ok":true,...}
    C-->>D: 종료 → SIGCHLD
    Note over D: 핸들러는 self-pipe에 1바이트만 씀
    D->>D: poll() 깨어남 → waitpid(WNOHANG)
    D->>C: fork + execv (SVC_PORT=9090)
    D->>D: 감사 로그 기록
```

## 5. 시나리오 2 — 서비스 강제 종료와 자동 복구 (예외 상황)
**전제**: `demo_ok`가 RUNNING, `restarts=0`.

1. 외부에서 `kill -9 <pid>`로 서비스가 강제 종료된다.
2. 데몬이 SIGCHLD를 받아 `waitpid`로 회수하고, `WIFSIGNALED`로 원인이 signal 9임을 기록한다.
3. 사용자가 요청한 중지가 아니고 `restarts(0) < max_restarts(3)`이므로 `restarts=1`로 올리고 다시 실행한다.
4. `svcctl status demo_ok` 결과: 새 PID, `"restarts":1`, `"state":"RUNNING"`.

**대안 흐름 — 계속 죽는 서비스**: `demo_crash`는 2초마다 `exit(1)`한다. 3번 재시작한 뒤에도 죽으면 데몬은 더 재시작하지 않고 FAILED로 둔다(크래시 루프 방지). 운영자가 다시 START하면 `restarts=0`으로 초기화된다.

```mermaid
stateDiagram-v2
    [*] --> STOPPED
    STOPPED --> RUNNING: START
    RUNNING --> STOPPING: STOP / RESTART
    STOPPING --> STOPPED: 회수 (STOP)
    STOPPING --> RUNNING: 회수 (RESTART)
    RUNNING --> RUNNING: 비정상 종료, restarts < max
    RUNNING --> FAILED: 비정상 종료, restarts ≥ max
    FAILED --> RUNNING: START (restarts=0)
```

## 6. 시나리오 3 — 위험한 요청 차단 (예외 상황)
1. 공격자가 `svcctl start hacker_svc`를 보낸다 → `FORBIDDEN_SERVICE`.
2. `svcctl config-set demo_ok exec /bin/sh`로 실행 파일을 바꾸려 한다 → `FORBIDDEN_KEY`.
3. AI에 "컴퓨터 파일 다 지워줘 rm -rf /"를 요청한다 → 어댑터가 1차로 거부하고 셸은 아예 호출하지 않는다(`shell=False`).
4. AI에 "demo_ok exec를 /bin/sh로 바꿔줘"를 요청한다 → 어댑터는 `config-set` 명령으로 바꾸지만 데몬이 2차로 `FORBIDDEN_KEY`를 돌려준다.
5. 모든 차단 요청이 감사 로그에 `result=DENIED_OR_ERR`로 남는다.

```mermaid
sequenceDiagram
    actor U as 사용자
    participant A as ai_ctl.py
    participant CLI as svcctl
    participant D as svc_daemon
    U->>A: "demo_ok exec를 /bin/sh로 바꿔줘"
    A->>A: 1차 검사 (허용 action 목록)
    A->>CLI: config-set demo_ok exec /bin/sh (shell=False)
    CLI->>D: CONFIG_SET demo_ok exec /bin/sh
    D->>D: 2차 검사: exec 변경 금지
    D-->>CLI: {"ok":false,"error":"FORBIDDEN_KEY"}
    D->>D: 감사 로그 DENIED_OR_ERR
    CLI-->>A: JSON 응답
    A-->>U: [2차 데몬 보안/정책 차단]
```
