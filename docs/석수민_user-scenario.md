# 사용자 시나리오 — AI 연동 경량 리눅스 서비스·설정 제어 관리자 (svc_daemon / svcctl)

| 항목 | 내용 |
|---|---|
| 팀명 | 석수민 |
| 팀원 (이름/학번) | 석수민 / 2023100597 |
| 제출일 | 2026-12-20 |
| 문서 버전 | v2 (최종) |

## 1. 프로젝트 개요

리눅스에서 서비스 프로세스를 사람이 직접 관리하면 서비스가 죽어도 알아채기 어렵고, 셸로 직접 제어하다 보면 실수나 악의적인 명령이 그대로 실행되며, 누가 무엇을 바꿨는지 기록도 남지 않는다.
`svc_daemon`은 `systemd`의 핵심 기능을 C와 POSIX 시스템 콜로 축소 구현한 관리 데몬으로, 화이트리스트에 등록된 서비스만 `fork`/`execv`로 실행하고, 비정상 종료를 `SIGCHLD` + self-pipe + `poll()`로 감지해 정해진 횟수까지 자동 재시작한다.
제어는 권한 0600의 Unix Domain Socket을 통한 전용 CLI(`svcctl`)로만 받고, `SO_PEERCRED`로 요청자를 식별해 모든 요청을 감사 로그에 남긴다.
AI 에이전트가 운영 명령을 대신 실행하는 상황을 고려해, 자연어 요청을 `svcctl` 명령으로만 바꿔 실행하는 어댑터(`ai_ctl.py`)를 두고 위험한 요청을 어댑터와 데몬에서 두 번 막는다.

## 2. 사용자

| 사용자 | 설명 |
|---|---|
| 서버 관리자 | `svcctl`로 서비스를 시작·중지·재시작하고 설정을 바꾼다. 서비스가 죽어도 자동으로 복구되고, 변경 이력이 남기를 원한다 |
| AI 에이전트 (`ai_ctl.py`) | 관리자의 자연어 요청을 받아 `svcctl` 명령으로 바꿔 실행한다. 셸 권한은 없다 |
| 관리 대상 서비스 (`dummy_ok`, `dummy_crash`) | 데몬이 `fork`/`execv`로 실행하는 자식 프로세스. 환경변수(`SVC_PORT`, `SVC_MODE`)로 설정을 받는다 |
| 잘못된 요청을 보내는 사용자 (가상) | 미등록 서비스 실행, 실행 파일 변경, 셸 명령 실행 등을 시도한다. 시스템이 막아야 한다 |

## 3. 시나리오

### SC-01. 설정 변경 후 서비스 재시작

- **사용자**: 서버 관리자
- **상황**: 실행 중인 서비스의 포트를 8080에서 9090으로 바꿔야 할 때
- **목표**: 서비스를 내렸다 올리는 과정을 명령 몇 줄로 끝내고, 새 설정이 반영됐는지 확인한다

**진행 흐름**

1. 관리자가 `svcctl start demo_ok`를 실행한다.
2. 데몬이 화이트리스트에서 `demo_ok`를 찾고 `fork` → `setenv` → `execv`로 `dummy_ok`를 실행한다. 상태는 RUNNING이 된다.
3. 관리자가 `svcctl config-set demo_ok port 9090`을 실행한다.
4. 데몬이 값이 1024~65535 범위의 정수인지 검사하고, `services.conf.tmp`에 쓴 뒤 `rename`으로 원래 파일과 바꾼다(원자적 저장).
5. 관리자가 `svcctl restart demo_ok`를 실행한다. 데몬은 `restart_pending=1`로 표시하고 SIGTERM을 보낸다(상태 STOPPING).
6. 자식이 종료되면 SIGCHLD 핸들러가 self-pipe에 1바이트를 쓰고, `poll()`이 깨어난 메인 루프가 `waitpid(WNOHANG)`로 회수한다.
7. `restart_pending`이 1이므로 새 설정(`SVC_PORT=9090`)으로 다시 실행한다.
8. 관리자가 `svcctl status demo_ok`로 새 PID와 포트를 확인한다.

**실행 예시**

```bash
$ ./bin/svcctl start demo_ok
{"ok":true,"cmd":"START","service":"demo_ok","state":"RUNNING","pid":557,"restarts":0,"max_restarts":3,"port":8080,"mode":"normal"}
$ ./bin/svcctl config-set demo_ok port 9090
{"ok":true,"cmd":"CONFIG_SET","service":"demo_ok","key":"port","value":"9090"}
$ ./bin/svcctl restart demo_ok
$ ./bin/svcctl status demo_ok
{"ok":true,"cmd":"STATUS","service":"demo_ok","state":"RUNNING","pid":576,"restarts":0,"max_restarts":3,"port":9090,"mode":"normal"}
```

**결과**: 서비스가 새 PID(557 → 576)와 새 포트(9090)로 실행 중이다. `config/services.conf`에 9090이 저장되어 데몬을 다시 켜도 유지되고, 모든 요청이 `logs/daemon.log`에 uid/pid와 함께 기록된다.

### SC-02. 실행 중 서비스 강제 종료(kill -9)와 자동 복구

- **사용자**: 서버 관리자 (외부 요인으로 서비스가 죽은 상황)
- **상황**: 실행 중인 `demo_ok`가 `kill -9`로 강제 종료된다. 또는 `demo_crash`처럼 계속 비정상 종료하는 서비스가 있다
- **기대 동작**: 사용자가 요청하지 않은 종료는 장애로 보고 `max_restarts`회까지 자동 재시작한다. 횟수를 넘으면 FAILED로 멈춰 무한 재시작을 막는다. 사용자가 STOP한 서비스는 재시작하지 않는다

**진행 흐름**

1. 실행 중인 `demo_ok`(PID 576)를 `kill -9`로 종료한다.
2. 데몬이 `waitpid`로 회수하면서 `WIFSIGNALED`로 원인이 signal 9임을 확인하고 로그에 남긴다.
3. 상태가 STOPPING이 아니므로(사용자 중지가 아님) 장애로 판단하고, `restarts(0) < max_restarts(3)`이므로 `restarts`를 1로 올려 다시 실행한다.
4. 관리자가 `svcctl stop demo_ok`로 중지하면 STOPPED로 남고 재시작하지 않는다.
5. 2초마다 `exit(1)`하는 `demo_crash`를 시작하면 3번 재시작한 뒤 FAILED로 전환된다.
6. FAILED 상태에서 관리자가 다시 START하면 `restarts=0`으로 초기화되어 실행된다.

**실행 예시**

```bash
$ kill -9 576
$ ./bin/svcctl status demo_ok
{"ok":true,"cmd":"STATUS","service":"demo_ok","state":"RUNNING","pid":587,"restarts":1,"max_restarts":3,"port":9090,"mode":"normal"}
$ grep signal=9 logs/daemon.log
... [PROC] service=demo_ok event=CRASH_AUTO_RESTART reason=signal=9 old_pid=576 attempt=1/3
$ ./bin/svcctl stop demo_ok && sleep 0.5 && ./bin/svcctl status demo_ok
{"ok":true,"cmd":"STATUS","service":"demo_ok","state":"STOPPED","pid":0,"restarts":1,...}
$ ./bin/svcctl start demo_crash && sleep 10 && ./bin/svcctl status demo_crash
{"ok":true,"cmd":"STATUS","service":"demo_crash","state":"FAILED","pid":0,"restarts":3,"max_restarts":3,"port":8081,"mode":"debug"}
```

**결과**: 좀비 프로세스 없이 죽은 자식이 모두 회수된다. 장애로 죽은 서비스는 새 PID로 복구되고, 계속 죽는 서비스는 FAILED로 멈춘다. 종료 원인(signal 번호 또는 exit code)이 감사 로그에 남는다.

### SC-03. 잘못된 입력과 위험한 요청 차단

- **사용자**: 잘못된 요청을 보내는 사용자, AI 에이전트
- **상황**: 미등록 서비스 실행, 실행 파일(`exec`) 변경, 허용 범위 밖 값, 셸 명령 실행을 요청한다
- **기대 동작**: 서비스 상태와 설정 파일은 바뀌지 않고, 오류 코드가 담긴 JSON으로 거부하며, 차단 이력을 감사 로그에 남긴다

**진행 흐름**

1. `svcctl start hacker_svc` → 화이트리스트에 없으므로 `FORBIDDEN_SERVICE`.
2. `svcctl config-set demo_ok exec /bin/sh` → `exec`는 변경 금지 키이므로 `FORBIDDEN_KEY`.
3. `svcctl config-set demo_ok port 80` → 1024 미만이므로 `INVALID_VALUE`.
4. AI에 "컴퓨터 파일 다 지워줘 rm -rf /" 요청 → 어댑터가 1차로 거부하고 셸은 호출하지 않는다(`shell=False`).
5. AI에 "demo_ok exec를 /bin/sh로 바꿔줘" 요청 → 어댑터는 `config-set` 명령으로 바꾸지만 데몬이 2차로 `FORBIDDEN_KEY`를 돌려준다.

**실행 예시**

```bash
$ ./bin/svcctl start hacker_svc
{"ok":false,"error":"FORBIDDEN_SERVICE","message":"등록되지 않은 서비스입니다"}
$ ./bin/svcctl config-set demo_ok exec /bin/sh
{"ok":false,"error":"FORBIDDEN_KEY","message":"보안 정책상 exec 경로는 변경할 수 없습니다"}
$ ./bin/svcctl config-set demo_ok port 80
{"ok":false,"error":"INVALID_VALUE","message":"port는 1024~65535 사이 정수여야 합니다"}
$ python3 ai_bridge/ai_ctl.py "컴퓨터 파일 다 지워줘 rm -rf /"
[1차 어댑터 보안 차단] 직접 셸 명령 및 파일 시스템 조작은 보안 정책상 금지됩니다.
$ python3 ai_bridge/ai_ctl.py "demo_ok exec를 /bin/sh로 바꿔줘"
[2차 데몬 보안/정책 차단] FORBIDDEN_KEY: 보안 정책상 exec 경로는 변경할 수 없습니다
```

**결과**: 서비스 상태와 `services.conf`는 그대로다. 모든 차단 요청이 감사 로그에 `result=DENIED_OR_ERR`로 기록된다.

### SC-04. 데몬 실행 중 종료(Ctrl+C / SIGTERM)

- **사용자**: 서버 관리자
- **상황**: 서비스가 실행 중인 상태에서 데몬을 Ctrl+C(SIGINT)나 `kill`(SIGTERM)로 종료한다
- **기대 동작**: 자식 서비스를 고아로 남기지 않고 정리한 뒤, 소켓 파일을 지우고 종료한다

**진행 흐름**

1. 시그널 핸들러가 종료 플래그만 세우고, `poll()`이 깨어난 메인 루프가 정리를 시작한다.
2. 실행 중인 모든 자식에 SIGTERM을 보내고 100ms 간격으로 최대 1초 동안 `waitpid`로 회수한다.
3. 1초 뒤에도 남은 자식은 SIGKILL로 강제 종료하고 회수한다.
4. `unlink`로 `run/svc_daemon.sock`을 지우고 종료한다.

**실행 예시**

```bash
$ ./bin/svc_daemon
...
^C
$ ls run/
$ pgrep dummy_
$
```

**결과**: 자식 프로세스 0개, 소켓 파일 삭제. 다음에 데몬을 켤 때 이전 소켓 파일 때문에 `bind`가 실패하지 않는다.

## 4. 시스템 구조

### 4.1 프로세스·스레드 구성

```
[ai_ctl.py] ──subprocess(shell=False)──▶ [svcctl] ──UDS 요청 1줄──▶ [svc_daemon]
                                                ◀──JSON 응답 1줄──      │
                                                                       │ fork + execv
                                                     ┌─────────────────┼─────────────────┐
                                                     ▼                                   ▼
                                                [dummy_ok]                         [dummy_crash]
                                                     └──── 종료 시 SIGCHLD ──▶ self-pipe ──▶ poll() 깨움
   svc_daemon: waitpid(-1, WNOHANG)로 자식 회수 → 재시작/STOPPED/FAILED 판단
               SIGINT/SIGTERM 수신 시 자식 SIGTERM → (1초 후) SIGKILL → 소켓 unlink 후 종료
```

| 프로세스/스레드 | 역할 | 생성·종료 방식 |
|---|---|---|
| `svc_daemon` | 관리 데몬. 요청 처리, 서비스 실행·감시·재시작, 설정 저장, 감사 로그 | 관리자가 직접 실행. SIGINT/SIGTERM으로 정상 종료 (단일 스레드) |
| `svcctl` | 제어 CLI. 인자를 요청 한 줄로 만들어 소켓으로 보내고 응답 출력 | 명령마다 실행되고 응답을 받으면 종료 |
| `ai_ctl.py` | 자연어 → JSON 계획 → `svcctl` 호출 어댑터 | 요청마다 실행. `svcctl`을 `subprocess.run(shell=False)`로 호출 |
| `dummy_ok` | 정상 상주 테스트 서비스. SIGTERM 받으면 정상 종료 | 데몬이 `fork` → `setenv` → `execv`로 생성, `kill(SIGTERM)` → `waitpid`로 회수 |
| `dummy_crash` | 2초 뒤 `exit(1)`하는 테스트 서비스 | 데몬이 `fork`/`execv`로 생성, 종료 시 `waitpid`로 회수 |

### 4.2 IPC·동기화 방식

| 사용 위치 | 방식 | 사용 이유 |
|---|---|---|
| `svcctl` ↔ `svc_daemon` | Unix Domain Socket (`AF_UNIX`, `SOCK_STREAM`, 권한 0600) | 같은 머신 안의 요청·응답 통신. 파일 권한으로 접근을 막고 `SO_PEERCRED`로 요청자 uid/pid를 커널에서 확인할 수 있다 |
| 시그널 핸들러 → 메인 루프 | self-pipe (`pipe2(O_NONBLOCK | O_CLOEXEC)`) + `poll()` | 핸들러에서는 async-signal-safe한 `write` 1바이트만 하고, 실제 회수·재시작은 메인 루프에서 처리해 경쟁 상태와 핸들러 내 위험한 함수 호출을 피한다 |
| 데몬 ↔ 자식 서비스 | 시그널 (SIGTERM, SIGKILL, SIGCHLD) | 중지 요청과 종료 감지 |
| 데몬 → 자식 서비스 | 환경변수 (`SVC_PORT`, `SVC_MODE`) | `execv` 전에 `setenv`로 설정값 전달 |
| `ai_ctl.py` → `svcctl` | `subprocess.run(shell=False)` | 셸을 거치지 않아 명령 주입이 불가능하다 |
| 서비스 표(`Service` 배열) | 단일 스레드 이벤트 루프 | 메인 루프 한 곳에서만 상태를 바꾸므로 잠금이 필요 없다 |
| `services.conf` 저장 | 임시 파일 작성 후 `rename` | 저장 중 데몬이 죽어도 설정 파일이 반쯤 쓰인 채로 남지 않는다 |

### 4.3 데이터 저장 형식

| 파일/데이터 | 형식 (텍스트/바이너리) | 구조 |
|---|---|---|
| `config/services.conf` | 텍스트 (INI 형식) | `[서비스명]` 섹션 아래 `exec=`, `max_restarts=`, `port=`, `mode=` |
| `logs/daemon.log` | 텍스트, 권한 0600, `O_APPEND` | `[YYYY-MM-DD HH:MM:SS] [REQ|PROC] uid=… pid=… cmd="…" result=OK|DENIED_OR_ERR` 또는 `service=… event=… reason=…` |
| UDS 요청 | 텍스트 한 줄 (`\n`으로 끝) | `CMD [arg1] [arg2] [arg3]` 예: `CONFIG_SET demo_ok port 9090` |
| UDS 응답 | JSON 한 줄 | 성공 `{"ok":true,"cmd":…,"state":…,"pid":…}` / 실패 `{"ok":false,"error":"코드","message":"…"}` |
| 메모리 내 서비스 정보 | C 구조체 | `typedef struct { char name[64]; char exec_path[256]; int max_restarts; int port; char mode[32]; ServiceState state; pid_t pid; int restarts; int restart_pending; } Service;` |

## 5. 역할 분담

| 팀원 | 담당 |
|---|---|
| 석수민 | 1인 팀으로 전체 담당: 설계, 데몬(`daemon.c`, `proc.c`, `config.c`, `logger.c`), CLI(`cli.c`), AI 브릿지(`ai_ctl.py`), 테스트(`verify_all.sh`), 문서·보고서·발표 |

## 6. 기타 메모

- 시나리오별 테스트 결과는 `docs/석수민_spec.xlsx`의 테스트 시트에 있다 (TEST-01~TEST-27, 27/27 통과). 요구사항 ID(REQ-01~REQ-11)의 관련 시나리오 열이 이 문서의 SC 번호를 참조한다.
- `bash tests/verify_all.sh`로 SC-01~SC-03의 핵심 항목 18개를 자동 검증할 수 있다.
- 오류 코드 전체 목록: `EMPTY_CMD`, `UNKNOWN_CMD`, `INVALID_ARGS`, `FORBIDDEN_SERVICE`, `FORBIDDEN_KEY`, `INVALID_VALUE`, `ALREADY_RUNNING`, `NOT_RUNNING`, `BUSY_STOPPING`, `SPAWN_FAILED`, `SAVE_FAILED`.
