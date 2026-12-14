import email
"""A tiny stand-in for a Fluxer instance, following the public API docs."""
import asyncio, json, threading, sys
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import websockets

HTTP, WS = 18080, 18081
polls = 0
sockets = []
loop = None
log = {"identify": 0, "resume": 0, "subscribe": 0, "ack": 0}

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
    def invite(self):
        code = self.path.rsplit("/", 1)[1]
        if code == "gone":
            return self.reply({"code": "UNKNOWN_INVITE", "message": "x"}, 404)
        self.reply({"code": code, "type": 0,
                    "guild": {"id": "900", "name": "Fresh Place", "icon": "iconhash"},
                    "channel": {"id": "901", "name": "welcome", "type": 0},
                    "member_count": 1234, "presence_count": 56})

    def do_GET(self):
        if self.path.startswith("/api/v1/invites/"):
            check("Authorization" not in self.headers, "invite lookup is anonymous")
            return self.invite()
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
        base = "/api/v1/channels/201/messages?limit=40"
        if self.path == base + "&before=501":
            return self.reply([msg(400, "much older")])
        check(self.path == base, self.path)
        self.reply([msg(502, "hi <@2> <:wave:9>", mentions=[{"id": "2", "global_name": "Sam"}],
                        attachments=[{"filename": "a.png"}]), msg(501, "first")])
    def upload(self, kind, raw):
        form = email.message_from_bytes(b"Content-Type: " + kind.encode() + b"\r\n\r\n" + raw)
        parts = {p.get_param("name", header="content-disposition"): p for p in form.get_payload()}
        payload = json.loads(parts["payload_json"].get_payload(decode=True))
        f = parts["files[0]"]
        data = f.get_payload(decode=True)
        check(self.headers["Authorization"] == "flx_test", "upload auth")
        check(self.path == "/api/v1/channels/201/messages", self.path)
        check(len(payload["nonce"]) <= 32, "upload nonce")
        check(payload["attachments"] == [{"id": 0, "filename": f.get_filename()}], "metadata")
        if f.get_filename() == "refuse.mp4":
            return self.reply({"code": "MISSING_PERMISSIONS"}, 403)
        check(data == b"0123456789" * 30000, "file contents")
        check(f.get_content_type() == ("image/jpeg" if f.get_filename() == "p.jpg" else "video/mp4"), "type")
        m = msg(800 if f.get_filename() == "p.jpg" else 801, payload["content"],
                attachments=[{"filename": f.get_filename()}])
        self.reply(m)

    def do_PATCH(self):
        check(self.headers["Authorization"] == "flx_test", "patch auth")
        body = json.loads(self.rfile.read(int(self.headers.get("Content-Length", 0))) or b"{}")
        if self.path == "/api/v1/users/@me/settings":
            log["settings"] = log.get("settings", 0) + 1
            if log["settings"] == 1:
                check(body == {"status": "dnd", "custom_status": {"text": "gone fishing"}}, f"status body {body}")
            else:
                check(body == {"status": "dnd", "custom_status": None}, f"clear body {body}")
            return self.reply({"status": body["status"]})
        check(self.path == "/api/v1/channels/201/messages/503", self.path)
        check(body == {"content": "edited text"}, f"edit body {body}")
        self.reply(msg(503, "edited text", edited_timestamp="2026-01-01T00:00:00.000000+00:00"))

    def do_DELETE(self):
        check(self.headers["Authorization"] == "flx_test", "delete auth")
        check(self.path == "/api/v1/channels/201/messages/503", self.path)
        log["delete"] = log.get("delete", 0) + 1
        check(log["delete"] < 2, "deleted twice")
        self.send_response(204)
        self.end_headers()

    def do_POST(self):
        if self.path.startswith("/api/v1/invites/"):
            check(self.headers["Authorization"] == "flx_test", "accept auth")
            self.rfile.read(int(self.headers.get("Content-Length", 0)))
            log["accept"] = log.get("accept", 0) + 1
            return self.invite()
        global polls
        raw = self.rfile.read(int(self.headers["Content-Length"] or 0))
        kind = self.headers.get("Content-Type", "")
        if kind.startswith("multipart/form-data"):
            return self.upload(kind, raw)
        body = json.loads(raw or b"{}")
        if self.path == "/api/v1/auth/handoff/initiate":
            return self.reply({"code": "ABCDEF-GHJKMN", "poll_secret": "s3cret"})
        if self.path == "/api/v1/auth/handoff/ABCDEF-GHJKMN/status":
            check(body == {"poll_secret": "s3cret"}, "poll body")
            polls += 1
            return self.reply({"status": "completed", "token": "flx_test"} if polls > 1
                              else {"status": "pending"})
        if self.path == "/api/v1/channels/201/typing":
            log["typing"] = log.get("typing", 0) + 1
            self.send_response(204)
            self.end_headers()
            return
        if self.path.endswith("/ack"):
            check(self.headers["Authorization"] == "flx_test", "ack auth")
            check(self.path.startswith("/api/v1/channels/201/messages/"), self.path)
            log["ack"] += 1
            check(log["ack"] < 8, "too many acks")
            self.send_response(204)
            self.end_headers()
            return
        check(self.path == "/api/v1/channels/201/messages", self.path)
        check(body.get("nonce") and len(body["nonce"]) <= 32, "nonce")
        if body["content"] == "a reply":
            check(body.get("message_reference") == {"message_id": "500", "channel_id": "201", "type": 0}, "ref")
            check(body.get("allowed_mentions") == {"replied_user": False}, "no ping")
        else:
            check("message_reference" not in body, "plain has no ref")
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
            ready = {"session_id": "sess", "user": {"id": "1", "username": "me"},
              "read_states": [{"id": "201", "last_message_id": "500", "mention_count": 2}],
              "user_guild_settings": [{"guild_id": "100", "channel_overrides": {"202": {"muted": True}}}], "users": [{"id": "2", "username": "sam", "global_name": "Sam"}],
              "user_settings": {"status": "idle", "custom_status": {"text": "hello"}},
              "presences": [{"user": {"id": "3"}, "status": "dnd"}],
              "private_channels": [{"id": "300", "type": 1, "recipients": [{"id": "2"}]}],
              "guilds": [{"id": "100", "properties": {"name": "Test Community"}, "channels": [
                  {"id": "201", "type": 0, "name": "general", "parent_id": "200", "position": 1, "last_message_id": "502"},
                  {"id": "200", "type": 4, "name": "Chat", "position": 0},
                  {"id": "202", "type": 0, "name": "lobby", "position": 5},
                  {"id": "203", "type": 2, "name": "voice", "position": 6}]}],
              "padding": "x" * 700000}     # large READY, split into fragments
            text = json.dumps({"op": 0, "t": "READY", "s": 1, "d": ready})
            await ws.send([text[i:i + 50000] for i in range(0, len(text), 50000)])
        elif op == 3:
            log["presence_op"] = log.get("presence_op", 0) + 1
            check(d["status"] == "dnd" and d["afk"] is False, f"op3 {d}")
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
                await dispatch(ws, "TYPING_START", {"channel_id": "201", "user_id": "2",
                                                     "timestamp": 1}, 2)
            mem = d["subscriptions"]["100"].get("members", [])
            check(isinstance(mem, list), "members list")
            if "2" in mem and not log.get("presence_sent"):
                log["presence_sent"] = 1
                await dispatch(ws, "PRESENCE_UPDATE", {"user": {"id": "2"}, "status": "idle"}, 2)

async def main():
    global loop
    loop = asyncio.get_running_loop()
    server = ThreadingHTTPServer(("127.0.0.1", HTTP), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    async with websockets.serve(gateway, "127.0.0.1", WS):
        print("ready", flush=True)
        await asyncio.Future()

asyncio.run(main())
