#!/usr/bin/env python3
"""
AI-OS Gemini HTTP->HTTPS Bridge (runs on host PC or LAN server).
AI-OS connects over HTTP (http://10.0.2.2:11434/gemini in QEMU),
and this bridge forwards requests over TLS HTTPS to Google Gemini API.

Usage:
  set GEMINI_API_KEY=AIza...
  python tools/gemini_bridge.py
"""

import http.server
import json
import os
import socketserver
import urllib.error
import urllib.request

HOST = "0.0.0.0"
PORT = int(os.environ.get("AIOS_BRIDGE_PORT", "11434"))
MODEL = os.environ.get("GEMINI_MODEL", "gemini-2.5-flash")


class BridgeHandler(http.server.BaseHTTPRequestHandler):
    def do_POST(self):
        length = int(self.headers.get("Content-Length", "0"))
        raw = self.rfile.read(length) if length > 0 else b"{}"
        try:
            req_json = json.loads(raw.decode("utf-8", errors="replace"))
        except Exception:
            req_json = {}

        api_key = req_json.get("api_key") or os.environ.get("GEMINI_API_KEY", "")
        contents = req_json.get("contents") or [{"parts": [{"text": "Hello"}]}]

        if not api_key:
            # Helpful local fallback message if user has not configured GEMINI_API_KEY yet
            reply = {
                "candidates": [{
                    "content": {
                        "parts": [{
                            "text": "Gemini Bridge reached! Set GEMINI_API_KEY on host (or run 'geminikey <KEY>' in AI-OS) to forward live requests to Google Gemini."
                        }]
                    }
                }]
            }
            out = json.dumps(reply).encode("utf-8")
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(out)))
            self.end_headers()
            self.wfile.write(out)
            return

        url = f"https://generativelanguage.googleapis.com/v1beta/models/{MODEL}:generateContent?key={api_key}"
        payload = json.dumps({
            "system_instruction": {
                "parts": [{
                    "text": (
                        "You are the AI assistant inside AI-OS (x86-64). When writing C programs for AI-OS C-Compiler, "
                        "use simple C (int, char*, while/for/if) and built-ins: print(str), print_int(n), "
                        "sleep_ms(ms), getpid(), uptime(). Keep responses concise and code clean without markdown fences unless asked."
                    )
                }]
            },
            "contents": contents
        }).encode("utf-8")

        req = urllib.request.Request(url, data=payload, headers={"Content-Type": "application/json"}, method="POST")
        try:
            with urllib.request.urlopen(req, timeout=30) as resp:
                body = resp.read()
                code = resp.status
        except urllib.error.HTTPError as e:
            code = e.code
            body = json.dumps({"text": f"Gemini API HTTP {e.code}: {e.read().decode('utf-8', 'replace')[:300]}"}).encode("utf-8")
        except Exception as e:
            code = 502
            body = json.dumps({"text": f"Bridge HTTPS error: {e}"}).encode("utf-8")

        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, fmt, *args):
        print(f"[AI-OS Gemini Bridge] {self.address_string()} - {fmt % args}")


if __name__ == "__main__":
    print(f"[AI-OS Gemini Bridge] Listening on http://{HOST}:{PORT}/gemini (model={MODEL})")
    with socketserver.ThreadingTCPServer((HOST, PORT), BridgeHandler) as srv:
        srv.serve_forever()
