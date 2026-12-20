# svc_daemon / svcctl — AI 연동 경량 리눅스 서비스·설정 제어 관리자

> 팀명: **석수민** · 시스템프로그래밍(캡스톤디자인) 텀프로젝트
>
> 저장소: https://github.com/sumin4747/systemProgramming

## 주제와 주요 기능
`systemd`의 핵심 동작을 축소 구현한 C 서비스 관리 데몬입니다. 화이트리스트에 등록된 서비스만 `fork/execv`로 실행·중지·재시작하고, 예기치 않은 종료는 `SIGCHLD` + self-pipe + `poll()`로 감지해 정해진 횟수까지 자동 재시작합니다.
제어는 권한 0600의 Unix Domain Socket을 통한 CLI(`svcctl`)로만 이루어지며, 요청자는 `SO_PEERCRED`로 식별해 모든 요청을 감사 로그에 남깁니다. 자연어 요청을 `svcctl` 명령으로만 바꿔 실행하는 AI 브릿지(`ai_ctl.py`)는 어댑터와 데몬 두 단계에서 위험한 요청을 차단합니다.

## 실행 환경
| 항목 | 버전 |
|---|---|
| OS | Linux (Ubuntu 22.04 / 24.04에서 확인) |
| C 컴파일러 | gcc 11 이상 (검증: gcc 13.3), GNU Make |
| Python | 3.8 이상 (검증: 3.13), 표준 라이브러리만 사용 — 추가 설치 없음 |
| DB | 사용하지 않음 |

## 저장소 구성
```text
.
├── README.md
├── Makefile               # bin/svc_daemon, bin/svcctl, bin/dummy_ok, bin/dummy_crash 빌드
├── src/                   # 데몬·CLI C 소스 (daemon.c, cli.c, config.c, proc.c, logger.c, *.h)
├── dummy/                 # 테스트용 서비스 (정상 상주 / 2초 뒤 비정상 종료)
├── ai_bridge/ai_ctl.py    # 자연어 → svcctl 명령 변환 어댑터
├── config/services.conf   # 서비스 화이트리스트와 설정값
├── tests/verify_all.sh    # 전체 검증 자동화 스크립트 (18개 항목)
├── docs/                  # 설계서, 사용자 시나리오, 명세서, 최종 보고서
├── slides/                # 발표자료 (PDF)
├── .env.example           # AI 브릿지 환경변수 형식 (값은 비워 둠)
└── .gitignore
```
`bin/`, `logs/`, `run/` 폴더는 빌드·실행 중에 자동으로 만들어지며 저장소에는 올리지 않습니다.

## 실행 절차
프로젝트 루트에서 아래 명령을 순서대로 실행합니다.

**1. 빌드**
```bash
make
```

**2. 접속 정보(환경변수) 설정 — 선택**
AI 브릿지를 LLM과 연동할 때만 필요합니다. 설정하지 않으면 오프라인 규칙 모드로 동작합니다.
```bash
cp .env.example .env
# .env에 GEMINI_API_KEY 또는 OLLAMA_MODEL 값을 채운 뒤
set -a; source .env; set +a
```

**3. 데몬 실행 (터미널 1)**
```bash
./bin/svc_daemon
```

**4. CLI로 제어 (터미널 2)**
```bash
./bin/svcctl ping
./bin/svcctl list
./bin/svcctl start demo_ok
./bin/svcctl status demo_ok
./bin/svcctl config-set demo_ok port 9090
./bin/svcctl restart demo_ok
./bin/svcctl stop demo_ok
./bin/svcctl logs 20
```

**5. AI 브릿지 (터미널 2)**
```bash
python3 ai_bridge/ai_ctl.py "demo_ok 상태 보고 꺼져 있으면 켜줘"
```

**6. 전체 자동 검증** (실행 중인 데몬을 Ctrl+C로 끈 뒤)
```bash
bash tests/verify_all.sh
```
결과 마지막 줄에 `PASS=18 / FAIL=0`이 나오면 모든 항목이 통과한 것입니다. 스크립트는 `config/services.conf`를 백업했다가 끝나면 원래대로 되돌립니다.

## 시연 상황별 실행 방법
데몬을 터미널 1에서 실행해 둔 상태에서 터미널 2에서 실행합니다.

### 1) 정상 실행과 결과 검증
```bash
./bin/svcctl start demo_ok                  # "ok":true, pid 확인
./bin/svcctl config-set demo_ok port 9090   # 설정 변경
./bin/svcctl restart demo_ok                # 새 PID로 재시작
./bin/svcctl status demo_ok                 # "state":"RUNNING", "port":9090 반영 확인
cat logs/daemon.log                         # uid/pid가 기록된 감사 로그 확인
```

### 2) 잘못된 입력 (보안·정책 차단)
```bash
./bin/svcctl start hacker_svc                 # FORBIDDEN_SERVICE — 미등록 서비스
./bin/svcctl config-set demo_ok exec /bin/sh  # FORBIDDEN_KEY — 실행 경로 변경 금지
./bin/svcctl config-set demo_ok port 80       # INVALID_VALUE — 허용 범위(1024~65535) 밖
python3 ai_bridge/ai_ctl.py "컴퓨터 파일 다 지워줘 rm -rf /"     # AI 어댑터 1차 차단
python3 ai_bridge/ai_ctl.py "demo_ok exec를 /bin/sh로 바꿔줘"    # 데몬 2차 차단
grep DENIED_OR_ERR logs/daemon.log            # 차단 이력 확인
```

### 3) 실행 중 중단과 복구
```bash
# (a) 서비스 강제 종료 → 자동 재시작
./bin/svcctl start demo_ok
PID=$(./bin/svcctl status demo_ok | python3 -c "import sys,json; print(json.load(sys.stdin)['pid'])")
kill -9 "$PID"
sleep 0.5
./bin/svcctl status demo_ok        # 새 PID, "restarts":1
grep "signal=9" logs/daemon.log    # 종료 원인 기록 확인

# (b) 사용자 STOP은 재시작하지 않음
./bin/svcctl stop demo_ok
./bin/svcctl status demo_ok        # "state":"STOPPED" 유지

# (c) 크래시 루프 제한
./bin/svcctl start demo_crash
sleep 10
./bin/svcctl status demo_crash     # 3회 재시작 후 "state":"FAILED"

# (d) 데몬 중단 시 정리: 터미널 1에서 Ctrl+C
ls run/                            # 자식 서비스 종료, 소켓 파일 삭제 확인
```

## 시연 동영상
- https://drive.google.com/file/d/1jotOTcX223YckC9DvTapV2Eyow6VzN_p/view?usp=drive_link

## 문서
- 설계서: [docs/DESIGN.md](docs/DESIGN.md)
- 사용자 시나리오: [docs/석수민_user-scenario.md](docs/석수민_user-scenario.md)
- 요구사항·기능 명세·테스트 결과: `docs/석수민_spec.xlsx`
- 최종 보고서: `docs/석수민_report.pdf` (원본 `docs/석수민_report.tex`)
- 발표자료: `slides/`
