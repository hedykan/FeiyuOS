#!/usr/bin/env python3
"""A scripted stand-in for the chat-completions API, for E2E runs that should not
spend real model calls (the Agent page's streaming, bubbles and queue).

    python3 tools/mock_model.py [--port 18765] [--script tests/mock_model/script.json]

The device's agent URL then points here (http://<this host>:18765/chat/completions).
The script is a list of cases; of those whose "match" occurs in the task's user
message, the longest match answers it.  A case is a list of rounds: round N answers the N-th request
of that task (counted from the assistant messages after the last user message).

    {"match": "讲个笑话", "rounds": [
        {"say": "第一句。第二句！", "chunk": 3, "delay_ms": 40},
        ...]}

Round fields (all optional):
  say         text streamed as content deltas, `chunk` characters at a time
  think       reasoning_content streamed first
  calls       [{"name": "read", "arguments": {"target": "settings://"}}] as tool calls
  delay_ms    pause between chunks (default 30)
  chunk       characters per content chunk (default 4)
  cut         stop the stream after this many characters of `say`, without [DONE]
  error       send {"error": {"message": ...}} instead of an answer (HTTP 200, in the stream)
  status      answer with this HTTP status and a JSON error body instead
A request without "stream": true gets the same round as one JSON response.
Every request is appended to --log (JSON lines) so a test can check what was sent.
"""
from __future__ import annotations

import argparse
import json
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_SCRIPT = ROOT / "tests" / "mock_model" / "script.json"
FALLBACK = [{"say": "（模拟模型）没有匹配的剧本。"}]


def user_and_round(messages: list) -> tuple[str, int]:
    last_user = max((i for i, m in enumerate(messages) if m.get("role") == "user"), default=-1)
    text = messages[last_user].get("content", "") if last_user >= 0 else ""
    if not isinstance(text, str):
        text = json.dumps(text, ensure_ascii=False)
    rounds = sum(1 for m in messages[last_user + 1:] if m.get("role") == "assistant")
    return text, rounds


class Handler(BaseHTTPRequestHandler):
    server_version = "mock-model/1"

    def log_message(self, *_):  # quiet
        pass

    def do_POST(self):
        length = int(self.headers.get("Content-Length", "0"))
        body = json.loads(self.rfile.read(length) or b"{}")
        text, n = user_and_round(body.get("messages", []))
        matched = [c for c in self.server.script if c.get("match", "") in text]
        rounds = max(matched, key=lambda c: len(c.get("match", "")))["rounds"] if matched else FALLBACK
        r = rounds[min(n, len(rounds) - 1)]
        with self.server.lock:
            with open(self.server.log, "a", encoding="utf-8") as f:
                f.write(json.dumps({"time": time.time(), "user": text, "round": n, "stream": bool(body.get("stream")),
                                    "reasoning_effort": body.get("reasoning_effort"),
                                    "assistant_reasoning": [m.get("reasoning_content") for m in body.get("messages", [])
                                                            if m.get("role") == "assistant" and m.get("tool_calls")]},
                                   ensure_ascii=False) + "\n")
        if r.get("status"):
            return self.reply_json(r["status"], {"error": {"message": r.get("error", "mock error")}})
        if not body.get("stream"):
            return self.reply_json(200, {"choices": [{"message": self.message(r), "finish_reason": "stop"}]})
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Transfer-Encoding", "chunked")
        self.end_headers()
        try:
            self.stream(r)
        except (BrokenPipeError, ConnectionResetError):
            pass

    @staticmethod
    def message(r: dict) -> dict:
        m = {"role": "assistant", "content": r.get("say", "")}
        if r.get("think"):
            m["reasoning_content"] = r["think"]
        if r.get("calls"):
            m["tool_calls"] = [{"id": f"call_{i}", "type": "function",
                                "function": {"name": c["name"], "arguments": json.dumps(c.get("arguments", {}), ensure_ascii=False)}}
                               for i, c in enumerate(r["calls"])]
        return m

    def reply_json(self, status: int, obj: dict):
        data = json.dumps(obj, ensure_ascii=False).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def chunk(self, text: str):
        data = text.encode()
        self.wfile.write(f"{len(data):x}\r\n".encode() + data + b"\r\n")
        self.wfile.flush()

    def event(self, obj: dict | str):
        self.chunk("data: " + (obj if isinstance(obj, str) else json.dumps(obj, ensure_ascii=False)) + "\n\n")

    def delta(self, d: dict, finish: str | None = None):
        self.event({"choices": [{"index": 0, "delta": d, "finish_reason": finish}]})

    def stream(self, r: dict):
        pause = r.get("delay_ms", 30) / 1000
        size = max(1, r.get("chunk", 4))
        self.delta({"role": "assistant", "content": ""})
        if r.get("error"):
            self.event({"error": {"message": r["error"], "type": "mock"}})
            self.chunk("")
            return
        think = r.get("think", "")
        for i in range(0, len(think), 16):
            self.delta({"reasoning_content": think[i:i + 16]})
            time.sleep(pause)
        say = r.get("say", "")
        end = min(len(say), r["cut"]) if "cut" in r else len(say)
        for i in range(0, end, size):
            self.delta({"content": say[i:min(i + size, end)]})
            time.sleep(pause)
        if "cut" in r:  # dropped mid-way: no finish, no [DONE]
            self.chunk("")
            return
        for i, c in enumerate(r.get("calls", [])):
            args = json.dumps(c.get("arguments", {}), ensure_ascii=False)
            self.delta({"tool_calls": [{"index": i, "id": f"call_{i}", "type": "function",
                                        "function": {"name": c["name"], "arguments": ""}}]})
            for j in range(0, len(args), 12):
                self.delta({"tool_calls": [{"index": i, "function": {"arguments": args[j:j + 12]}}]})
                time.sleep(pause / 3)
        self.delta({}, "tool_calls" if r.get("calls") else "stop")
        self.event("[DONE]")
        self.chunk("")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--port", type=int, default=18765)
    parser.add_argument("--script", default=str(DEFAULT_SCRIPT))
    parser.add_argument("--log", default="/tmp/mock_model.jsonl")
    args = parser.parse_args()
    server = ThreadingHTTPServer(("0.0.0.0", args.port), Handler)
    server.script = json.loads(Path(args.script).read_text(encoding="utf-8"))
    server.log = args.log
    server.lock = threading.Lock()
    print(f"mock model on :{args.port}, {len(server.script)} cases, log {args.log}", flush=True)
    server.serve_forever()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
