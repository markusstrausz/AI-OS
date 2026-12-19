#!/usr/bin/env python3
"""
AI-OS Local AI Bridge (runs on host PC).
AI-OS connects over HTTP (http://10.0.2.2:11434/gemini in QEMU), and this
bridge keeps credentials strictly on the host side while enforcing:
  - localhost binding by default (127.0.0.1)
  - no guest-supplied API keys unless AIOS_ALLOW_CLIENT_KEY=1
  - request body size limits, timeouts, and per-IP rate limiting
  - optional local model HTTP API backend (Ollama or OpenAI-compatible)

Environment variables:
  AIOS_BRIDGE_HOST        Bind address (default: 127.0.0.1)
  AIOS_BRIDGE_PORT        Listen port (default: 11434)
  AIOS_RATE_LIMIT_PER_MIN Max POST requests per minute per IP (default: 20)
  AIOS_TIMEOUT_SEC        Upstream HTTP timeout in seconds (default: 30)
  AIOS_MAX_BODY_BYTES     Max request JSON payload in bytes (default: 65536)
  AIOS_ALLOW_CLIENT_KEY   Set to 1 to allow guest payload api_key (default: 0)
  GEMINI_API_KEY          Host-side Gemini API key (never sent back to guest)
  GEMINI_MODEL            Gemini model name (default: gemini-2.5-flash)
  AIOS_LOCAL_LLM_URL      Optional local HTTP LLM endpoint, e.g.:
                          http://127.0.0.1:11434/api/generate (Ollama)
                          http://127.0.0.1:1234/v1/chat/completions (OpenAI-compat)
  AIOS_LOCAL_MODEL        Local model name (default: llama3.2)
"""

import collections
import http.server
import json
import os
import socketserver
import threading
import time
import urllib.error
import urllib.request

HOST = os.environ.get("AIOS_BRIDGE_HOST", "127.0.0.1")
PORT = int(os.environ.get("AIOS_BRIDGE_PORT", "11434"))
MODEL = os.environ.get("GEMINI_MODEL", "gemini-2.5-flash")
LOCAL_LLM_URL = os.environ.get("AIOS_LOCAL_LLM_URL", "").strip()
LOCAL_MODEL = os.environ.get("AIOS_LOCAL_MODEL", "llama3.2").strip()
RATE_LIMIT_PER_MIN = max(1, int(os.environ.get("AIOS_RATE_LIMIT_PER_MIN", "20")))
TIMEOUT_SEC = max(2, int(os.environ.get("AIOS_TIMEOUT_SEC", "30")))
MAX_BODY_BYTES = max(1024, int(os.environ.get("AIOS_MAX_BODY_BYTES", "65536")))
ALLOW_CLIENT_KEY = os.environ.get("AIOS_ALLOW_CLIENT_KEY", "0") == "1"

SYSTEM_PROMPT = (
    "You are the AI assistant inside AI-OS (x86-64). When writing C programs for AI-OS C-Compiler, "
    "use simple C (int, char*, while/for/if) and built-ins: print(str), print_int(n), "
    "sleep_ms(ms), getpid(), uptime(). Keep responses concise and code clean without markdown fences unless asked."
)

_rate_lock = threading.Lock()
_rate_buckets = collections.defaultdict(collections.deque)


def _check_rate_limit(client_ip: str) -> bool:
    now = time.monotonic()
    window = 60.0
    with _rate_lock:
        q = _rate_buckets[client_ip]
        while q and (now - q[0]) > window:
            q.popleft()
        if len(q) >= RATE_LIMIT_PER_MIN:
            return False
        q.append(now)
        return True


def _extract_prompt(contents) -> str:
    parts_out = []
    if isinstance(contents, list):
        for item in contents:
            if not isinstance(item, dict):
                continue
            for p in item.get("parts") or []:
                if isinstance(p, dict) and isinstance(p.get("text"), str):
                    parts_out.append(p["text"])
    return "\n".join(parts_out).strip() or "Hello"


def _wrap_reply(text: str) -> bytes:
    return json.dumps({
        "candidates": [{
            "content": {
                "parts": [{"text": text}]
            }
        }]
    }).encode("utf-8")


def _call_local_llm(prompt: str):
    if "/chat/completions" in LOCAL_LLM_URL:
        payload = json.dumps({
            "model": LOCAL_MODEL,
            "messages": [
                {"role": "system", "content": SYSTEM_PROMPT},
                {"role": "user", "content": prompt},
            ],
            "stream": False,
        }).encode("utf-8")
    else:
        payload = json.dumps({
            "model": LOCAL_MODEL,
            "system": SYSTEM_PROMPT,
            "prompt": prompt,
            "stream": False,
        }).encode("utf-8")

    req = urllib.request.Request(
        LOCAL_LLM_URL,
        data=payload,
        headers={"Content-Type": "application/json"},
        method="POST",
    )
    with urllib.request.urlopen(req, timeout=TIMEOUT_SEC) as resp:
        data = json.loads(resp.read().decode("utf-8", errors="replace"))
        if isinstance(data.get("response"), str):
            text = data["response"]
        elif isinstance(data.get("choices"), list) and data["choices"]:
            msg = data["choices"][0].get("message") or {}
            text = msg.get("content") or str(data["choices"][0])
        else:
            text = json.dumps(data)[:2000]
        return resp.status, _wrap_reply(text)


class BridgeHandler(http.server.BaseHTTPRequestHandler):
    def _send_json(self, code: int, body: bytes):
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        if self.path != "/health":
            self._send_json(404, json.dumps({"error": "Not found"}).encode("utf-8"))
            return
        mode = "local_llm" if LOCAL_LLM_URL else ("gemini" if os.environ.get("GEMINI_API_KEY") else "demo")
        info = {
            "status": "ok",
            "mode": mode,
            "rate_limit_per_min": RATE_LIMIT_PER_MIN,
            "timeout_sec": TIMEOUT_SEC,
            "client_key_allowed": ALLOW_CLIENT_KEY,
        }
        self._send_json(200, json.dumps(info).encode("utf-8"))

    def do_POST(self):
        if self.path not in ("/gemini", "/ask"):
            self._send_json(404, json.dumps({"error": "Unknown endpoint"}).encode("utf-8"))
            return

        client_ip = self.client_address[0]
        if not _check_rate_limit(client_ip):
            self._send_json(429, _wrap_reply("Rate limit exceeded. Please wait a moment and try again."))
            return

        try:
            length = int(self.headers.get("Content-Length", "0"))
        except ValueError:
            self._send_json(400, json.dumps({"error": "Invalid Content-Length"}).encode("utf-8"))
            return
        if length < 0 or length > MAX_BODY_BYTES:
            self._send_json(413, json.dumps({"error": f"Payload exceeds {MAX_BODY_BYTES} bytes"}).encode("utf-8"))
            return

        raw = self.rfile.read(length) if length > 0 else b"{}"
        try:
            req_json = json.loads(raw.decode("utf-8", errors="replace"))
            if not isinstance(req_json, dict):
                req_json = {}
        except Exception:
            self._send_json(400, json.dumps({"error": "Invalid JSON"}).encode("utf-8"))
            return

        contents = req_json.get("contents") or [{"parts": [{"text": "Hello"}]}]
        prompt = _extract_prompt(contents)

        # Prefer local HTTP LLM backend when configured
        if LOCAL_LLM_URL:
            try:
                code, body = _call_local_llm(prompt)
                self._send_json(code, body)
            except urllib.error.HTTPError as e:
                msg = f"Local LLM HTTP {e.code}: {e.read().decode('utf-8', 'replace')[:300]}"
                self._send_json(e.code, _wrap_reply(msg))
            except Exception as e:
                self._send_json(502, _wrap_reply(f"Local LLM connection error: {e}"))
            return

        api_key = os.environ.get("GEMINI_API_KEY", "")
        if not api_key and ALLOW_CLIENT_KEY:
            api_key = str(req_json.get("api_key") or "").strip()

        if not api_key:
            msg = (
                "Local AI Bridge reached (host-only credentials mode). "
                "Set GEMINI_API_KEY or AIOS_LOCAL_LLM_URL on the host to enable live responses."
            )
            self._send_json(200, _wrap_reply(msg))
            return

        url = f"https://generativelanguage.googleapis.com/v1beta/models/{MODEL}:generateContent?key={api_key}"
        payload = json.dumps({
            "system_instruction": {"parts": [{"text": SYSTEM_PROMPT}]},
            "contents": contents,
        }).encode("utf-8")

        req = urllib.request.Request(
            url,
            data=payload,
            headers={"Content-Type": "application/json"},
            method="POST",
        )
        try:
            with urllib.request.urlopen(req, timeout=TIMEOUT_SEC) as resp:
                body = resp.read()
                code = resp.status
        except urllib.error.HTTPError as e:
            code = e.code
            body = _wrap_reply(f"Gemini API HTTP {e.code}: {e.read().decode('utf-8', 'replace')[:300]}")
        except Exception as e:
            code = 502
            body = _wrap_reply(f"Bridge HTTPS error: {e}")

        self._send_json(code, body)

    def log_message(self, fmt, *args):
        print(f"[AI-OS AI Bridge] {self.address_string()} - {fmt % args}")


if __name__ == "__main__":
    mode = f"local_llm ({LOCAL_LLM_URL})" if LOCAL_LLM_URL else f"gemini ({MODEL})"
    print(f"[AI-OS AI Bridge] Listening on http://{HOST}:{PORT}/gemini | mode={mode} | rate={RATE_LIMIT_PER_MIN}/min | timeout={TIMEOUT_SEC}s")
    with socketserver.ThreadingTCPServer((HOST, PORT), BridgeHandler) as srv:
        srv.daemon_threads = True
        srv.serve_forever()
