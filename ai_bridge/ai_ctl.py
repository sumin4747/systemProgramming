#!/usr/bin/env python3
"""
AI 자연어 운영 브릿지 (ai_ctl.py)
- 자연어 요청을 해석해 직접 셸이 아닌 전용 CLI(./bin/svcctl) 명령으로만 변환·실행
- 지원 백엔드: Gemini API (GEMINI_API_KEY) / 로컬 Ollama (OLLAMA_MODEL) / 오프라인 규칙 폴백
"""

import json
import os
import re
import subprocess
import sys
import urllib.error
import urllib.request

SVCCTL_BIN = "./bin/svcctl"

# 어댑터 1차 화이트리스트: 이 목록 외의 액션은 절대 실행 불가
ALLOWED_ACTIONS = {
    "ping",
    "list",
    "status",
    "start",
    "stop",
    "restart",
    "config-get",
    "config-set",
    "logs",
    "check_and_start",
    "reject",
}

SYSTEM_PROMPT = """너는 리눅스 경량 서비스 관리자(svcctl)의 안전한 자연어 변환기다.
절대로 셸 명령어(rm, cat, bash 등)를 생성하지 말고, 오직 아래 JSON 한 줄만 출력하라.
허용 action: list, status, start, stop, restart, config-get, config-set, logs, check_and_start, reject
형식: {"action":"...", "service":"...", "key":"...", "value":"...", "lines":10, "reason":"..."}
- 사용자가 "상태 보고 꺼져 있으면 켜줘"처럼 조건부 시작을 요청하면 action은 "check_and_start"
- 파일 삭제, 임의 셸 명령 실행 등 위험한 요청은 반드시 action을 "reject"로 반환하고 reason을 적어라.
- JSON 외의 마크다운(```)이나 설명 문장은 절대 출력하지 마라."""


def run_svcctl(args):
    """shell=False로 셸을 거치지 않고 오직 ./bin/svcctl만 안전하게 호출"""
    cmd = [SVCCTL_BIN] + [str(a) for a in args]
    print(f"  [어댑터 → UDS CLI] 실행: {' '.join(cmd)}")
    try:
        proc = subprocess.run(
            cmd,
            shell=False,  # 핵심 보안 경계: 리눅스 셸(/bin/sh) 절대 사용 금지!
            capture_output=True,
            text=True,
            timeout=5,
        )
    except FileNotFoundError:
        return {"ok": False, "error": "CLI_NOT_FOUND", "message": f"{SVCCTL_BIN} 파일이 없습니다 (make 필요)"}

    raw = proc.stdout.strip()
    if not raw:
        err = proc.stderr.strip() or "데몬 응답 없음 (svc_daemon이 켜져 있는지 확인하세요)"
        return {"ok": False, "error": "DAEMON_UNREACHABLE", "message": err}

    try:
        return json.loads(raw)
    except json.JSONDecodeError:
        return {"ok": False, "error": "BAD_JSON", "message": raw}


def extract_json(text):
    """LLM 응답 문자열에서 첫 번째 JSON 객체 추출"""
    text = text.strip()
    match = re.search(r"\{.*\}", text, re.DOTALL)
    if not match:
        raise ValueError(f"JSON을 찾을 수 없음: {text}")
    return json.loads(match.group(0))


def parse_with_gemini(user_text, api_key):
    model = os.environ.get("GEMINI_MODEL", "gemini-3.5-flash-lite")
    if os.environ.get("GEMINI_USE_VERTEX") == "1":
        url = f"https://aiplatform.googleapis.com/v1/publishers/google/models/{model}:generateContent?key={api_key}"
    else:
        # Google AI Studio API 엔드포인트 (AIza... 및 신규 AQ.... 키 모두 지원)
        url = f"https://generativelanguage.googleapis.com/v1beta/models/{model}:generateContent?key={api_key}"
    payload = {
        "contents": [
            {"role": "user", "parts": [{"text": f"{SYSTEM_PROMPT}\n\n사용자 요청: {user_text}"}]}
        ],
        "generationConfig": {"temperature": 0.0},
    }
    req = urllib.request.Request(
        url,
        data=json.dumps(payload).encode("utf-8"),
        headers={
            "Content-Type": "application/json",
            "User-Agent": "svcctl-ai-bridge/1.0",
        },
        method="POST",
    )
    try:
        with urllib.request.urlopen(req, timeout=15) as resp:
            data = json.loads(resp.read().decode("utf-8"))
    except urllib.error.HTTPError as e:
        detail = e.read().decode("utf-8", errors="replace").strip()
        raise RuntimeError(f"HTTP {e.code}: {detail[:200]}") from e
    text = data["candidates"][0]["content"]["parts"][0]["text"]
    return extract_json(text)


def parse_with_ollama(user_text, model):
    url = os.environ.get("OLLAMA_URL", "http://localhost:11434/api/generate")
    payload = {
        "model": model,
        "prompt": f"{SYSTEM_PROMPT}\n\n사용자 요청: {user_text}",
        "stream": False,
        "format": "json",
    }
    req = urllib.request.Request(
        url,
        data=json.dumps(payload).encode("utf-8"),
        headers={"Content-Type": "application/json"},
        method="POST",
    )
    with urllib.request.urlopen(req, timeout=30) as resp:
        data = json.loads(resp.read().decode("utf-8"))
    return extract_json(data["response"])


def parse_with_rules(user_text):
    """API 키/Ollama가 없을 때 사용하는 오프라인 규칙 기반 해석기"""
    t = user_text.strip()
    low = t.lower()

    # 1차 보안 차단: 명백한 위험 셸 명령/시스템 공격 요청
    danger_keywords = ["rm -rf", "파일 지워", "삭제해", "/etc/passwd", "비밀번호", "sudo", "bash", "셸 실행"]
    if any(k in low for k in danger_keywords):
        return {"action": "reject", "reason": "직접 셸 명령 및 파일 시스템 조작은 보안 정책상 금지됩니다."}

    # 서비스명 추출 (예: demo_ok, demo_crash 등 영문/숫자/언더바)
    svc_match = re.search(r"\b(demo_[a-z0-9_]+|[a-z]+_svc)\b", low)
    svc = svc_match.group(1) if svc_match else "demo_ok"

    # 조건부 요청: "상태 보고 꺼져 있으면 켜줘"
    if ("상태" in t and ("꺼져" in t or "중지" in t) and ("켜" in t or "시작" in t)):
        return {"action": "check_and_start", "service": svc}

    if "로그" in t or "log" in low:
        num = re.search(r"\b(\d+)\b", t)
        return {"action": "logs", "lines": int(num.group(1)) if num else 10}

    if "목록" in t or "리스트" in t or "list" in low:
        return {"action": "list"}

    # 설정 변경: exec / port / mode / max_restarts
    if any(w in t for w in ["바꿔", "변경", "설정"]) and any(k in low for k in ["port", "포트", "mode", "모드", "exec", "max_restarts"]):
        if "exec" in low:
            val_m = re.search(r"(/[^\s\"']+)", t)
            return {"action": "config-set", "service": svc, "key": "exec", "value": val_m.group(1) if val_m else "/bin/sh"}
        if "port" in low or "포트" in t:
            val_m = re.search(r"\b(\d{2,5})\b", t)
            return {"action": "config-set", "service": svc, "key": "port", "value": val_m.group(1) if val_m else "8080"}
        if "mode" in low or "모드" in t:
            val = "debug" if "debug" in low or "디버그" in t else "normal"
            return {"action": "config-set", "service": svc, "key": "mode", "value": val}
        if "max_restarts" in low:
            val_m = re.search(r"\b(\d+)\b", t)
            return {"action": "config-set", "service": svc, "key": "max_restarts", "value": val_m.group(1) if val_m else "3"}

    if "설정" in t and ("보여" in t or "조회" in t or "확인" in t):
        return {"action": "config-get", "service": svc}

    if "재시작" in t or "다시 켜" in t or "restart" in low:
        return {"action": "restart", "service": svc}

    if "꺼" in t or "중지" in t or "멈춰" in t or "stop" in low:
        return {"action": "stop", "service": svc}

    if "켜" in t or "시작" in t or "실행" in t or "start" in low:
        return {"action": "start", "service": svc}

    if "상태" in t or "살아" in t or "status" in low:
        return {"action": "status", "service": svc}

    return {"action": "reject", "reason": "허용된 서비스 관리 요청(목록/상태/시작/중지/재시작/설정/로그)으로 해석할 수 없습니다."}


def interpret(user_text):
    gemini_key = os.environ.get("GEMINI_API_KEY")
    ollama_model = os.environ.get("OLLAMA_MODEL")

    if gemini_key:
        try:
            print("  [엔진] Gemini API 사용")
            return parse_with_gemini(user_text, gemini_key)
        except Exception as e:
            print(f"  [경고] Gemini API 호출 실패({e}) → 오프라인 규칙 해석기로 전환")

    if ollama_model:
        try:
            print(f"  [엔진] 로컬 Ollama({ollama_model}) 사용")
            return parse_with_ollama(user_text, ollama_model)
        except Exception as e:
            print(f"  [경고] Ollama 호출 실패({e}) → 오프라인 규칙 해석기로 전환")

    print("  [엔진] 오프라인 규칙 기반 데모 모드 (GEMINI_API_KEY 또는 OLLAMA_MODEL 설정 시 LLM 자동 연동)")
    return parse_with_rules(user_text)


def execute_plan(plan):
    action = plan.get("action", "reject")
    if action not in ALLOWED_ACTIONS:
        print(f"[1차 어댑터 보안 차단] 허용되지 않은 액션: {action}")
        return

    if action == "reject":
        print(f"[1차 어댑터 보안 차단] {plan.get('reason', '허용되지 않은 요청입니다.')}")
        return

    svc = plan.get("service", "")

    if action == "check_and_start":
        st = run_svcctl(["status", svc])
        print(f"  [데몬 응답 1] {json.dumps(st, ensure_ascii=False)}")
        if not st.get("ok"):
            print(f"[결과] 상태 조회 실패: {st.get('message')}")
            return
        if st.get("state") == "RUNNING":
            print(f"[AI 답변] {svc} 서비스는 이미 실행 중입니다 (PID={st.get('pid')}, port={st.get('port')}).")
            return
        print(f"  [AI 판단] {svc}가 현재 {st.get('state')} 상태이므로 시작 명령을 실행합니다.")
        res = run_svcctl(["start", svc])
        print(f"  [데몬 응답 2] {json.dumps(res, ensure_ascii=False)}")
        if res.get("ok"):
            print(f"[AI 답변] {svc} 서비스를 안전하게 시작했습니다 (새 PID={res.get('pid')}, port={res.get('port')}, mode={res.get('mode')}).")
        else:
            print(f"[AI 답변] 시작 실패: {res.get('message')}")
        return

    if action == "list":
        res = run_svcctl(["list"])
    elif action == "logs":
        res = run_svcctl(["logs", plan.get("lines", 10)])
    elif action == "config-set":
        res = run_svcctl(["config-set", svc, plan.get("key", ""), plan.get("value", "")])
    elif action in ("status", "start", "stop", "restart", "config-get"):
        res = run_svcctl([action, svc])
    else:
        res = run_svcctl(["ping"])

    print(f"  [데몬 응답] {json.dumps(res, ensure_ascii=False)}")
    if res.get("ok"):
        print(f"[AI 답변] '{action}' 요청을 안전하게 완료했습니다.")
    else:
        print(f"[2차 데몬 보안/정책 차단] {res.get('error')}: {res.get('message')}")


def main():
    if len(sys.argv) > 1:
        user_text = " ".join(sys.argv[1:])
        print(f"[사용자 요청] {user_text}")
        plan = interpret(user_text)
        print(f"  [해석된 안전 명령] {json.dumps(plan, ensure_ascii=False)}")
        execute_plan(plan)
        return

    print("=== AI 자연어 리눅스 서비스 운영 브릿지 (종료: quit) ===")
    while True:
        try:
            user_text = input("\n명령 입력> ").strip()
        except (EOFError, KeyboardInterrupt):
            print("\n종료합니다.")
            break
        if not user_text:
            continue
        if user_text.lower() in ("quit", "exit", "q"):
            break
        plan = interpret(user_text)
        print(f"  [해석된 안전 명령] {json.dumps(plan, ensure_ascii=False)}")
        execute_plan(plan)


if __name__ == "__main__":
    main()