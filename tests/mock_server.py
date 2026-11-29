"""A tiny stand-in for a Fluxer instance, following the public API docs."""
import asyncio, json, threading, sys
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import websockets

HTTP, WS = 18080, 18081
polls = 0
sockets = []
loop = None
log = {"identify": 0, "resume": 0, "subscribe": 0}

def msg(i, text, **extra):
    return {"id": str(i), "channel_id": "201", "content": text,
            "author": {"id": "2", "username": "sam", "global_name": "Sam"}, **extra}

def check(cond, what):
    if not cond:
        print("SERVER CHECK FAILED:", what, flush=True)

async def dispatch(ws, t, d, s):
    await ws.send(json.dumps({"op": 0, "t": t, "s": s, "d": d}))

class Handler(BaseHTTPRequestHandler):
    def log_message(self, *a): pass
    def reply(self, body, code=200):
        data = json.dumps(body).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)
    def do_GET(self):
        if self.path == "/.well-known/fluxer":
            # Like a web app answering with its page: the client must try /api.
            page = b"<!doctype html><title>app</title>"
            self.send_response(200)
            self.send_header("Content-Length", str(len(page)))
            self.end_headers()
            return self.wfile.write(page)
        if self.path == "/api/.well-known/fluxer":
            self.send_response(301)
            self.send_header("Location", "/moved")
            self.send_header("Content-Length", "0")
            return self.end_headers()
        if self.path == "/moved":
            return self.reply({"endpoints": {"api_public": f"http://127.0.0.1:{HTTP}/api",
                "gateway": f"ws://127.0.0.1:{WS}", "webapp": "https://web.example"}})
        check(self.headers["Authorization"] == "flx_test", "auth header")
        check(self.path == "/api/v1/channels/201/messages?limit=40", self.path)
        self.reply([msg(502, "hi <@2> <:wave:9>", mentions=[{"id": "2", "global_name": "Sam"}],
                        attachments=[{"filename": "a.png"}]), msg(501, "first")])
    def do_POST(self):
        global polls
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"] or 0)) or b"{}")
        if self.path == "/api/v1/auth/handoff/initiate":
            return self.reply({"code": "ABCDEF-GHJKMN", "poll_secret": "s3cret"})
        if self.path == "/api/v1/auth/handoff/ABCDEF-GHJKMN/status":
            check(body == {"poll_secret": "s3cret"}, "poll body")
            polls += 1
            return self.reply({"status": "completed", "token": "flx_test"} if polls > 1
                              else {"status": "pending"})
        check(self.path == "/api/v1/channels/201/messages", self.path)
        check(body.get("nonce") and len(body["nonce"]) <= 32, "nonce")
        m = msg(600 if body["content"] != "revoke me" else 601, body["content"])
        async def after():
            ws = sockets[-1]
            if body["content"] == "revoke me":
                await ws.close(4004, "Invalid token")
            else:
                await dispatch(ws, "MESSAGE_CREATE", m, 3)
                await asyncio.sleep(0.3)
                await ws.send(json.dumps({"op": 7}))
        asyncio.run_coroutine_threadsafe(after(), loop)
        self.reply(m)

async def gateway(ws):
    sockets.append(ws)
    check("v=1" in ws.request.path and "encoding=json" in ws.request.path, ws.request.path)
    await ws.send(json.dumps({"op": 10, "d": {"heartbeat_interval": 500}}))
    async for raw in ws:
        p = json.loads(raw)
        op, d = p["op"], p["d"]
        if op == 1:
            await ws.send(json.dumps({"op": 11}))
        elif op == 2:
            log["identify"] += 1
            check(d["token"] == "flx_test" and "properties" in d, "identify")
            ready = {"session_id": "sess", "users": [{"id": "2", "username": "sam", "global_name": "Sam"}],
              "private_channels": [{"id": "300", "type": 1, "recipients": [{"id": "2"}]}],
              "guilds": [{"id": "100", "properties": {"name": "Test Community"}, "channels": [
                  {"id": "201", "type": 0, "name": "general", "parent_id": "200", "position": 1},
                  {"id": "200", "type": 4, "name": "Chat", "position": 0},
                  {"id": "202", "type": 0, "name": "lobby", "position": 5},
                  {"id": "203", "type": 2, "name": "voice", "position": 6}]}],
              "padding": "x" * 700000}     # large READY, split into fragments
            text = json.dumps({"op": 0, "t": "READY", "s": 1, "d": ready})
            await ws.send([text[i:i + 50000] for i in range(0, len(text), 50000)])
        elif op == 6:
            log["resume"] += 1
            check(d == {"token": "flx_test", "session_id": "sess", "seq": 3}, f"resume {d}")
            await dispatch(ws, "MESSAGE_CREATE", msg(700, "replayed after resume"), 4)
            await dispatch(ws, "RESUMED", {}, 4)
        elif op == 14:
            log["subscribe"] += 1
            check(d["subscriptions"]["100"]["active"] is True, "subscribe")
            if log["subscribe"] == 1:
                await asyncio.sleep(0.3)
                await dispatch(ws, "MESSAGE_CREATE", msg(503, "live after subscribe"), 2)

async def main():
    global loop
    loop = asyncio.get_running_loop()
    server = ThreadingHTTPServer(("127.0.0.1", HTTP), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    async with websockets.serve(gateway, "127.0.0.1", WS):
        print("ready", flush=True)
        await asyncio.Future()

asyncio.run(main())
