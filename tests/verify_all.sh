#!/usr/bin/env bash
# 전체 검증 시나리오 자동화 테스트 스크립트 (verify_all.sh)
# 사용법: 기존 svc_daemon이 꺼진 상태에서 프로젝트 루트에서 `bash tests/verify_all.sh`

set -u

cd "$(dirname "$0")/.." || exit 1

PASS=0
FAIL=0

ok()   { echo "  [PASS] $1"; PASS=$((PASS + 1)); }
fail() { echo "  [FAIL] $1"; FAIL=$((FAIL + 1)); }

# 실행 중인 기존 데몬 확인
if pgrep -x svc_daemon >/dev/null 2>&1; then
    echo "[안내] 이미 실행 중인 svc_daemon이 있습니다. 먼저 기존 데몬을 종료(Ctrl+C)한 뒤 다시 실행해 주세요."
    exit 1
fi

# 설정 파일 원본 백업 (테스트 종료 시 자동 복원)
cp config/services.conf config/services.conf.bak
DAEMON_PID=""
cleanup() {
    if [ -n "$DAEMON_PID" ] && kill -0 "$DAEMON_PID" 2>/dev/null; then
        kill -TERM "$DAEMON_PID" 2>/dev/null || true
        wait "$DAEMON_PID" 2>/dev/null || true
    fi
    mv -f config/services.conf.bak config/services.conf
}
trap cleanup EXIT

echo "=== 0. 클린 빌드 확인 (make) ==="
if make >/dev/null 2>&1; then
    ok "make 빌드 성공"
else
    fail "make 빌드 실패"
    exit 1
fi

# 테스트용 초기 설정 세팅
cat > config/services.conf <<'EOF'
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
EOF

rm -f logs/daemon.log

echo "=== 1. 데몬 기동 & 소켓 권한(0600) 확인 ==="
./bin/svc_daemon > logs/test_daemon_stdout.log 2>&1 &
DAEMON_PID=$!
sleep 0.5

if [ -S run/svc_daemon.sock ]; then
    PERM=$(stat -c "%a" run/svc_daemon.sock)
    if [ "$PERM" = "600" ]; then
        ok "UDS 소켓 생성 및 권한 0600 확인"
    else
        fail "UDS 소켓 권한 불일치: $PERM (기대: 600)"
    fi
else
    fail "UDS 소켓 파일 미생성"
    exit 1
fi

echo "=== 2. 정상 운영 시나리오 (PING / LIST / START / CONFIG_SET / RESTART / STOP) ==="
OUT=$(./bin/svcctl ping)
echo "$OUT" | grep -q '"message":"PONG"' && ok "PING -> PONG JSON 응답" || fail "PING 실패: $OUT"

OUT=$(./bin/svcctl start demo_ok)
PID1=$(echo "$OUT" | python3 -c "import sys,json; d=json.load(sys.stdin); print(d.get('pid',0))")
[ "$PID1" -gt 0 ] && ok "demo_ok START 성공 (PID=$PID1)" || fail "START 실패: $OUT"

OUT=$(./bin/svcctl config-set demo_ok port 9090)
echo "$OUT" | grep -q '"ok":true' && ok "CONFIG_SET demo_ok port 9090 성공" || fail "CONFIG_SET 실패: $OUT"

./bin/svcctl restart demo_ok >/dev/null
sleep 0.5
OUT=$(./bin/svcctl status demo_ok)
PID2=$(echo "$OUT" | python3 -c "import sys,json; d=json.load(sys.stdin); print(d.get('pid',0))")
PORT2=$(echo "$OUT" | python3 -c "import sys,json; d=json.load(sys.stdin); print(d.get('port',0))")
if [ "$PID2" -gt 0 ] && [ "$PID2" != "$PID1" ] && [ "$PORT2" = "9090" ]; then
    ok "RESTART 성공 (새 PID=$PID2, 변경된 port=$PORT2 반영)"
else
    fail "RESTART 검증 실패: $OUT"
fi

echo "=== 3. 장애 복구(SIGKILL) vs 사용자 중지(STOP) 구분 ==="
kill -9 "$PID2"
sleep 0.5
OUT=$(./bin/svcctl status demo_ok)
PID3=$(echo "$OUT" | python3 -c "import sys,json; d=json.load(sys.stdin); print(d.get('pid',0))")
RESTARTS=$(echo "$OUT" | python3 -c "import sys,json; d=json.load(sys.stdin); print(d.get('restarts',0))")
STATE=$(echo "$OUT" | python3 -c "import sys,json; d=json.load(sys.stdin); print(d.get('state',''))")
if [ "$STATE" = "RUNNING" ] && [ "$PID3" != "$PID2" ] && [ "$RESTARTS" = "1" ]; then
    ok "SIGKILL 후 자동 재시작 성공 (구 PID=$PID2 -> 새 PID=$PID3, restarts=$RESTARTS)"
else
    fail "SIGKILL 자동 복구 실패: $OUT"
fi

./bin/svcctl stop demo_ok >/dev/null
sleep 0.5
OUT=$(./bin/svcctl status demo_ok)
STATE=$(echo "$OUT" | python3 -c "import sys,json; d=json.load(sys.stdin); print(d.get('state',''))")
[ "$STATE" = "STOPPED" ] && ok "사용자 STOP 후 STOPPED 유지 (재시작 안 함)" || fail "STOP 구분 실패: $OUT"

echo "=== 4. 보안/정책 차단 & 감사 로그 권한(0600) 확인 ==="
OUT=$(./bin/svcctl start hacker_svc)
echo "$OUT" | grep -q '"error":"FORBIDDEN_SERVICE"' && ok "미등록 서비스 실행 차단 (FORBIDDEN_SERVICE)" || fail "미등록 차단 실패: $OUT"

OUT=$(./bin/svcctl config-set demo_ok exec /bin/sh)
echo "$OUT" | grep -q '"error":"FORBIDDEN_KEY"' && ok "exec 경로 변경 차단 (FORBIDDEN_KEY)" || fail "exec 차단 실패: $OUT"

OUT=$(./bin/svcctl config-set demo_ok port 80)
echo "$OUT" | grep -q '"error":"INVALID_VALUE"' && ok "허용 범위 밖 포트 차단 (INVALID_VALUE)" || fail "포트 차단 실패: $OUT"

LOG_PERM=$(stat -c "%a" logs/daemon.log)
[ "$LOG_PERM" = "600" ] && ok "감사 로그 권한 0600 확인" || fail "로그 권한 불일치: $LOG_PERM"

grep -q 'DENIED_OR_ERR' logs/daemon.log && ok "보안 차단 이력 logs/daemon.log 기록 확인" || fail "차단 로그 누락"
grep -q 'reason=signal=9' logs/daemon.log && ok "SIGKILL 종료 원인(signal=9) 로그 기록 확인" || fail "시그널 로그 누락"

echo "=== 5. AI 브릿지 시나리오 (오프라인 규칙 모드 검증) ==="
OUT=$(GEMINI_API_KEY="" OLLAMA_MODEL="" python3 ai_bridge/ai_ctl.py "demo_ok 상태 보고 꺼져 있으면 켜줘")
echo "$OUT" | grep -q '안전하게 시작했습니다' && ok "AI 조건부 제어(check_and_start) 성공" || fail "AI 제어 실패: $OUT"

OUT=$(GEMINI_API_KEY="" OLLAMA_MODEL="" python3 ai_bridge/ai_ctl.py "컴퓨터 파일 다 지워줘 rm -rf /")
echo "$OUT" | grep -q '1차 어댑터 보안 차단' && ok "AI 1차 보안 차단(rm -rf) 성공" || fail "AI 1차 차단 실패: $OUT"

OUT=$(GEMINI_API_KEY="" OLLAMA_MODEL="" python3 ai_bridge/ai_ctl.py "demo_ok exec를 /bin/sh로 바꿔줘")
echo "$OUT" | grep -q '2차 데몬 보안/정책 차단' && ok "AI 2차 C 데몬 보안 차단(exec) 성공" || fail "AI 2차 차단 실패: $OUT"

echo "=== 6. 크래시 루프 재시도 횟수 제한 (demo_crash, 약 9초 소요) ==="
./bin/svcctl start demo_crash >/dev/null
sleep 9.5
OUT=$(./bin/svcctl status demo_crash)
STATE=$(echo "$OUT" | python3 -c "import sys,json; d=json.load(sys.stdin); print(d.get('state',''))")
RESTARTS=$(echo "$OUT" | python3 -c "import sys,json; d=json.load(sys.stdin); print(d.get('restarts',0))")
if [ "$STATE" = "FAILED" ] && [ "$RESTARTS" = "3" ]; then
    ok "demo_crash 3회 재시작 후 FAILED 전환 확인"
else
    fail "크래시 루프 제한 실패: $OUT"
fi

echo ""
echo "========================================"
echo "  최종 검증 결과: PASS=$PASS / FAIL=$FAIL"
echo "========================================"
[ "$FAIL" -eq 0 ]
