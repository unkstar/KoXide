#!/usr/bin/env python3
"""KoXide 跨容器 HTTP 控制 API 与内置调试页面（零第三方依赖）

安全模型：
- 默认无鉴权，但强制按 CIDR 白名单校验客户端 IP；
- 未配置 KOXIDE_API_ALLOW_CIDR 时，默认仅允许 localhost（127.0.0.1/32, ::1/128）且仅监听 127.0.0.1；
- 显式配置 KOXIDE_API_ALLOW_CIDR（例如 192.168.2.0/24）后，允许对应内网网段跨容器访问（自动附带回环地址以便本机自检）。
"""
import ipaddress
import json
import os
import socket
import struct
import sys
import time
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlparse

KXP_MAGIC = 0x4B4F5850
KXP_VERSION = 1
KXP_ACK = 0x30
KXP_NACK = 0x31
KXP_STATE = 0x32
KXP_CTL_REVOKE = 0x50
KXP_CTL_STATUS = 0x51
KXP_CTL_SWITCH = 0x52

KXP_CAP_SESSION_PRESERVING = 0x1
KXP_CAP_INVALID = 0x80000000

KXP_ERR_NAMES = {
    0: "OK",
    1: "BUSY",
    2: "BAD_VERSION",
    3: "UNKNOWN_TYPE",
    4: "NO_SUCH_BACKEND",
    5: "REVOKED",
    6: "TIMEOUT",
    7: "PANEL_GONE",
    8: "KMS_BUSY",
    9: "MODE_UNSUPPORTED",
    10: "NOT_READY",
    11: "INTERNAL",
    12: "NO_PANEL",
}

TOUCH_ROUTE_FILE = "/run/koxide-touch-route"


def find_panel_dir():
    env_dir = os.environ.get("KOXIDE_PANEL_DIR", "").strip()
    candidates = [d for d in (env_dir, "/opt/panel", "/srv/koxide/panel") if d]
    for d in candidates:
        if os.path.exists(os.path.join(d, "lease.sock")):
            return d
    for d in candidates:
        if os.path.isdir(d):
            return d
    return "/opt/panel"


def parse_allow_cidrs(raw):
    nets = []
    has_non_loopback = False
    for item in (raw or "").split(","):
        s = item.strip()
        if not s:
            continue
        net = ipaddress.ip_network(s, strict=False)
        nets.append(net)
        if not net.is_loopback:
            has_non_loopback = True
    # 始终保留本机回环（便于本机 koxide doctor / curl 巡检）
    for lo in ("127.0.0.0/8", "::1/128"):
        lo_net = ipaddress.ip_network(lo)
        if not any(lo_net.subnet_of(n) for n in nets if n.version == lo_net.version):
            nets.append(lo_net)
    return nets, has_non_loopback


def ip_allowed(client_ip, nets):
    try:
        ip = ipaddress.ip_address(client_ip)
    except ValueError:
        return False
    if isinstance(ip, ipaddress.IPv6Address) and ip.ipv4_mapped:
        ip = ip.ipv4_mapped
    return any(ip in net for net in nets)


def read_touch_route():
    out = {}
    try:
        with open(TOUCH_ROUTE_FILE, "r", encoding="utf-8") as f:
            for line in f:
                if "=" in line:
                    k, v = line.strip().split("=", 1)
                    out[k.strip()] = v.strip()
    except OSError:
        pass
    return out


class ShimError(Exception):
    def __init__(self, http_code, err_code, message):
        super().__init__(message)
        self.http_code = http_code
        self.err_code = err_code
        self.message = message


def kxp_call(msg_type, payload=b"", timeout=3.0):
    sock_path = os.path.join(find_panel_dir(), "lease.sock")
    if not os.path.exists(sock_path):
        raise ShimError(HTTPStatus.SERVICE_UNAVAILABLE, "SHIM_UNAVAILABLE", f"lease socket not found: {sock_path}")
    sk = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
    try:
        sk.settimeout(timeout)
        sk.connect(sock_path)
        hdr = struct.pack("<IBBHII", KXP_MAGIC, KXP_VERSION, msg_type, 0, 1, len(payload))
        sk.send(hdr + payload)
        data = sk.recv(4096)
        if len(data) < 16:
            raise ShimError(HTTPStatus.BAD_GATEWAY, "BAD_REPLY", "truncated reply from shim")
        magic, ver, rtype, _flags, _req, plen = struct.unpack_from("<IBBHII", data, 0)
        if magic != KXP_MAGIC or ver != KXP_VERSION or len(data) < 16 + plen:
            raise ShimError(HTTPStatus.BAD_GATEWAY, "BAD_REPLY", "invalid header from shim")
        return rtype, data[16 : 16 + plen]
    except ShimError:
        raise
    except socket.timeout:
        raise ShimError(HTTPStatus.GATEWAY_TIMEOUT, "SHIM_TIMEOUT", "shim socket timed out")
    except OSError as e:
        raise ShimError(HTTPStatus.SERVICE_UNAVAILABLE, "SHIM_UNAVAILABLE", str(e))
    finally:
        try:
            sk.close()
        except OSError:
            pass


def query_status():
    rtype, pl = kxp_call(KXP_CTL_STATUS, b"", timeout=2.0)
    if rtype != KXP_STATE or len(pl) < 366:
        raise ShimError(HTTPStatus.BAD_GATEWAY, "BAD_STATE", f"unexpected reply type={rtype} len={len(pl)}")
    panel_id, connected = struct.unpack_from("<HH", pl, 0)
    conn_id, crtc_id, mode_w, mode_h, lease_active, client_pid, lease_seq, frame_seq = struct.unpack_from("<8I", pl, 4)
    agent_count = struct.unpack_from("<H", pl, 36)[0]
    holder_len = min(pl[38], 63)
    holder = pl[39 : 39 + holder_len].decode("utf-8", errors="ignore")
    has_caps = len(pl) >= 402
    holder_caps = struct.unpack_from("<I", pl, 366)[0] if has_caps else KXP_CAP_SESSION_PRESERVING
    agent_caps = struct.unpack_from("<8I", pl, 370) if has_caps else (KXP_CAP_SESSION_PRESERVING,) * 8

    agents = []
    for i in range(min(agent_count, 8)):
        alen = min(pl[102 + i], 32)
        aname = pl[110 + i * 32 : 110 + i * 32 + alen].decode("utf-8", errors="ignore")
        caps = agent_caps[i]
        agents.append(
            {
                "name": aname,
                "active": bool(lease_active and aname == holder),
                "session_preserving": bool(caps & KXP_CAP_SESSION_PRESERVING),
                "invalid": bool(caps & KXP_CAP_INVALID),
            }
        )

    return {
        "ok": True,
        "panel_id": panel_id,
        "connected": bool(connected),
        "mode": f"{mode_w}x{mode_h}" if mode_w and mode_h else "",
        "mode_w": mode_w,
        "mode_h": mode_h,
        "connector_id": conn_id,
        "crtc_id": crtc_id,
        "lease_active": bool(lease_active),
        "lease_seq": lease_seq,
        "holder": holder,
        "holder_session_preserving": bool(holder_caps & KXP_CAP_SESSION_PRESERVING) if holder else True,
        "client_pid": client_pid,
        "frames": frame_seq,
        "agents": agents,
        "touch_route": read_touch_route(),
    }


def do_switch(target, wait_sec=0.0):
    target = (target or "").strip()
    if not target or len(target) > 63:
        raise ShimError(HTTPStatus.BAD_REQUEST, "INVALID_TARGET", "target must be 1..63 bytes")
    tb = target.encode("utf-8")
    if len(tb) > 63:
        raise ShimError(HTTPStatus.BAD_REQUEST, "INVALID_TARGET", "target exceeds 63 bytes")
    payload = struct.pack("<B63s", len(tb), tb)
    prev_st = None
    if wait_sec > 0:
        try:
            prev_st = query_status()
        except ShimError:
            prev_st = None
    t0 = time.monotonic()
    rtype, pl = kxp_call(KXP_CTL_SWITCH, payload, timeout=6.0)
    if rtype == KXP_NACK and len(pl) >= 7:
        _req, err, mlen = struct.unpack_from("<IHB", pl, 0)
        msg = pl[7 : 7 + min(mlen, 63)].decode("utf-8", errors="ignore")
        err_name = KXP_ERR_NAMES.get(err, f"ERR_{err}")
        code = HTTPStatus.CONFLICT if err == 1 else (HTTPStatus.NOT_FOUND if err == 4 else HTTPStatus.BAD_REQUEST)
        raise ShimError(code, err_name, msg or err_name)
    if rtype != KXP_ACK or len(pl) < 6:
        raise ShimError(HTTPStatus.BAD_GATEWAY, "BAD_REPLY", f"unexpected switch reply type={rtype}")
    _req, status = struct.unpack_from("<IH", pl, 0)
    if status != 0:
        err_name = KXP_ERR_NAMES.get(status, f"ERR_{status}")
        raise ShimError(HTTPStatus.BAD_REQUEST, err_name, f"switch rejected: {err_name}")

    waited_ms = int((time.monotonic() - t0) * 1000)
    if wait_sec > 0:
        deadline = time.monotonic() + min(wait_sec, 15.0)
        prev_holder = prev_st["holder"] if prev_st else ""
        prev_seq = prev_st["lease_seq"] if prev_st else 0
        prev_frames = prev_st["frames"] if prev_st else -1
        granted_at = None
        while time.monotonic() < deadline:
            st = query_status()
            if st["lease_active"] and st["holder"] == target:
                if prev_holder == target:
                    return {
                        "ok": True,
                        "target": target,
                        "holder": st["holder"],
                        "waited_ms": int((time.monotonic() - t0) * 1000),
                        "status": st,
                    }
                if st["lease_seq"] != prev_seq:
                    if granted_at is None:
                        granted_at = time.monotonic()
                    # 等待新源完成 FIRST_FRAME（垫片清除切源事务锁），避免紧邻下一次切换触发 409 BUSY
                    if st["frames"] != prev_frames or (time.monotonic() - granted_at) >= 0.45:
                        return {
                            "ok": True,
                            "target": target,
                            "holder": st["holder"],
                            "waited_ms": int((time.monotonic() - t0) * 1000),
                            "status": st,
                        }
            time.sleep(0.15)
        st = query_status()
        raise ShimError(
            HTTPStatus.GATEWAY_TIMEOUT,
            "SWITCH_WAIT_TIMEOUT",
            f"switch to '{target}' not confirmed within {wait_sec:.1f}s (current holder: {st['holder'] or 'none'})",
        )
    return {"ok": True, "target": target, "waited_ms": waited_ms}


def do_cycle(wait_sec=0.0):
    st = query_status()
    valid = [a["name"] for a in st["agents"] if not a["invalid"]]
    if not valid:
        raise ShimError(HTTPStatus.SERVICE_UNAVAILABLE, "NO_VALID_AGENT", "no valid display sources registered")
    cur = st["holder"]
    if cur in valid:
        nxt = valid[(valid.index(cur) + 1) % len(valid)]
    else:
        nxt = valid[0]
    if nxt == cur and len(valid) == 1:
        return {"ok": True, "previous": cur, "target": nxt, "holder": cur, "changed": False, "status": st}
    res = do_switch(nxt, wait_sec=wait_sec)
    res["previous"] = cur
    res["changed"] = True
    return res


def do_revoke():
    rtype, _pl = kxp_call(KXP_CTL_REVOKE, b"", timeout=6.0)
    if rtype != KXP_ACK:
        raise ShimError(HTTPStatus.BAD_GATEWAY, "BAD_REPLY", f"unexpected revoke reply type={rtype}")
    return {"ok": True, "holder": ""}


DEBUG_HTML = """<!doctype html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>KoXide 副屏源切换调试台</title>
<style>
  :root{--bg:#0f141b;--card:#18202b;--bd:#2a3545;--tx:#e8eef7;--mut:#8b9bb0;--acc:#3b82f6;--ok:#22c55e;--warn:#f59e0b;--err:#ef4444}
  *{box-sizing:border-box}
  body{margin:0;background:var(--bg);color:var(--tx);font:15px/1.5 system-ui,-apple-system,sans-serif;padding:20px}
  .wrap{max-width:760px;margin:0 auto;display:grid;gap:14px}
  .card{background:var(--card);border:1px solid var(--bd);border-radius:12px;padding:16px}
  h1{margin:0 0 4px;font-size:20px;display:flex;align-items:center;justify-content:space-between;gap:10px}
  .sub{color:var(--mut);font-size:13px}
  .grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(150px,1fr));gap:10px;margin-top:10px}
  .kv{background:#111720;border:1px solid var(--bd);border-radius:8px;padding:10px}
  .kv .k{color:var(--mut);font-size:12px}
  .kv .v{font-weight:600;margin-top:2px;word-break:break-all}
  .sources{display:grid;gap:10px;margin-top:10px}
  .src-btn{display:flex;align-items:center;justify-content:space-between;width:100%;padding:12px 14px;border-radius:10px;border:1px solid var(--bd);background:#121923;color:var(--tx);cursor:pointer;font-size:15px;transition:.15s}
  .src-btn:hover{border-color:var(--acc);background:#162233}
  .src-btn.active{border-color:var(--ok);background:#11261b}
  .src-btn:disabled{opacity:.55;cursor:wait}
  .badges{display:flex;gap:6px;align-items:center}
  .badge{font-size:11px;padding:2px 7px;border-radius:999px;font-weight:600}
  .b-ok{background:#163826;color:#4ade80}
  .b-warn{background:#3b290b;color:#fbbf24}
  .b-err{background:#3b1419;color:#f87171}
  .bar{display:flex;flex-wrap:wrap;gap:8px;margin-top:12px;align-items:center}
  button.act{padding:9px 14px;border-radius:8px;border:1px solid var(--bd);background:#1f2a38;color:var(--tx);cursor:pointer;font-size:14px}
  button.act:hover{border-color:var(--acc)}
  button.act.primary{background:var(--acc);border-color:var(--acc);color:#fff}
  button.act.danger{border-color:#7f1d1d;color:#fca5a5}
  .msg{font-size:13px;min-height:20px;margin-top:8px}
  .msg.ok{color:#4ade80}.msg.err{color:#f87171}
  pre{margin:8px 0 0;background:#0b0f14;border:1px solid var(--bd);border-radius:8px;padding:10px;overflow:auto;font-size:12px;color:#b8c7dc;max-height:260px}
  label.tog{font-size:13px;color:var(--mut);display:flex;align-items:center;gap:6px;margin-left:auto}
</style>
</head>
<body>
<div class="wrap">
  <div class="card">
    <h1><span>KoXide 副屏调试台</span><span id="pill" class="badge b-warn">连接中…</span></h1>
    <div class="sub">HTTP 控制接口调试页面 · <code>/api/v1/status</code> · <code>/api/v1/switch</code> · <code>/api/v1/cycle</code> · <code>/api/v1/revoke</code></div>
    <div class="grid" id="meta"></div>
  </div>
  <div class="card">
    <div style="font-weight:600">已注册显示源（点击切换）</div>
    <div class="sources" id="sources"></div>
    <div class="bar">
      <button class="act primary" onclick="cycleSource()">轮转下一源 (Cycle)</button>
      <button class="act danger" onclick="revokeLease()">待机 PM5544 (Revoke)</button>
      <button class="act" onclick="refresh()">立即刷新</button>
      <label class="tog"><input type="checkbox" id="auto" checked> 自动刷新(2s)</label>
    </div>
    <div class="msg" id="msg"></div>
  </div>
  <div class="card">
    <div style="font-weight:600">最近一次 API 响应</div>
    <pre id="raw">{}</pre>
  </div>
</div>
<script>
let busy = false;
function setMsg(text, cls) {
  const el = document.getElementById('msg');
  el.textContent = text || '';
  el.className = 'msg ' + (cls || '');
}
function render(st) {
  const pill = document.getElementById('pill');
  pill.textContent = st.connected ? ('在线 ' + (st.mode || '')) : '未连接';
  pill.className = 'badge ' + (st.connected ? 'b-ok' : 'b-err');
  const tr = st.touch_route || {};
  const meta = [
    ['当前源 (holder)', st.holder || '待机 (PM5544)'],
    ['租约状态', st.lease_active ? ('active #' + st.lease_seq) : 'free'],
    ['触摸路由', tr.target || 'none'],
    ['首帧计数', String(st.frames ?? 0)]
  ];
  document.getElementById('meta').innerHTML = meta.map(([k,v]) =>
    '<div class="kv"><div class="k">'+k+'</div><div class="v">'+v+'</div></div>').join('');
  const box = document.getElementById('sources');
  if (!st.agents || !st.agents.length) {
    box.innerHTML = '<div class="sub">当前没有已注册的显示源</div>';
    return;
  }
  box.innerHTML = '';
  for (const a of st.agents) {
    const btn = document.createElement('button');
    btn.className = 'src-btn' + (a.active ? ' active' : '');
    btn.disabled = busy;
    const badges = [];
    if (a.active) badges.push('<span class="badge b-ok">当前</span>');
    if (!a.session_preserving) badges.push('<span class="badge b-warn">切换重建会话</span>');
    if (a.invalid) badges.push('<span class="badge b-err">invalid</span>');
    btn.innerHTML = '<span>'+a.name+'</span><span class="badges">'+badges.join('')+'</span>';
    btn.onclick = () => switchTo(a, st);
    box.appendChild(btn);
  }
}
async function api(method, path, body) {
  const opt = { method, headers: {} };
  if (body !== undefined) {
    opt.headers['Content-Type'] = 'application/json';
    opt.body = JSON.stringify(body);
  }
  const r = await fetch(path, opt);
  const data = await r.json().catch(() => ({ ok: false, error: 'HTTP_' + r.status }));
  document.getElementById('raw').textContent = JSON.stringify({ status: r.status, data }, null, 2);
  if (!r.ok || data.ok === false) throw new Error(data.message || data.error || ('HTTP ' + r.status));
  return data;
}
async function refresh() {
  try {
    const st = await api('GET', '/api/v1/status');
    render(st);
  } catch (e) {
    document.getElementById('pill').textContent = '异常';
    document.getElementById('pill').className = 'badge b-err';
    setMsg('查询失败: ' + e.message, 'err');
  }
}
async function switchTo(agent, st) {
  if (busy) return;
  if (st.holder && !st.holder_session_preserving && st.holder !== agent.name) {
    if (!confirm('当前源 ' + st.holder + ' 为非会话保持后端，切走将终止其会话，确定切换？')) return;
  }
  busy = true;
  setMsg('正在切换至 ' + agent.name + ' …', '');
  try {
    const res = await api('POST', '/api/v1/switch', { target: agent.name, wait: 6 });
    if (res.status) render(res.status);
    setMsg('已切换至 ' + agent.name + ' (' + (res.waited_ms || 0) + ' ms)', 'ok');
  } catch (e) {
    setMsg('切换失败: ' + e.message, 'err');
    await refresh();
  } finally {
    busy = false;
    await refresh();
  }
}
async function cycleSource() {
  if (busy) return;
  busy = true;
  setMsg('正在轮转到下一个可用源…', '');
  try {
    const res = await api('POST', '/api/v1/cycle', { wait: 6 });
    if (res.status) render(res.status);
    setMsg(res.changed ? ('已切至 ' + res.holder) : '当前仅有一个可用源', 'ok');
  } catch (e) {
    setMsg('轮转失败: ' + e.message, 'err');
  } finally {
    busy = false;
    await refresh();
  }
}
async function revokeLease() {
  if (busy) return;
  busy = true;
  setMsg('正在归还租约进入待机…', '');
  try {
    await api('POST', '/api/v1/revoke', {});
    setMsg('已进入 PM5544 待机画面', 'ok');
  } catch (e) {
    setMsg('操作失败: ' + e.message, 'err');
  } finally {
    busy = false;
    await refresh();
  }
}
refresh();
setInterval(() => { if (!busy && document.getElementById('auto').checked) refresh(); }, 2000);
</script>
</body>
</html>
"""


class KoXideAPIHandler(BaseHTTPRequestHandler):
    server_version = "KoXideAPI/1.0"

    def log_message(self, fmt, *args):
        print(f"[koxide-api] {self.client_address[0]} {fmt % args}", flush=True)

    def _cors_headers(self):
        origin = self.headers.get("Origin")
        self.send_header("Access-Control-Allow-Origin", origin if origin else "*")
        self.send_header("Vary", "Origin")
        self.send_header("Access-Control-Allow-Methods", "GET, POST, OPTIONS")
        self.send_header("Access-Control-Allow-Headers", "Content-Type")
        self.send_header("Access-Control-Allow-Private-Network", "true")
        self.send_header("Access-Control-Max-Age", "600")

    def _send_json(self, code, obj):
        body = json.dumps(obj, ensure_ascii=False).encode("utf-8")
        self.send_response(int(code))
        self._cors_headers()
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def _send_html(self, code, html):
        body = html.encode("utf-8")
        self.send_response(int(code))
        self._cors_headers()
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def _check_access(self):
        client_ip = self.client_address[0]
        if not ip_allowed(client_ip, self.server.allow_nets):
            self._send_json(
                HTTPStatus.FORBIDDEN,
                {
                    "ok": False,
                    "error": "FORBIDDEN",
                    "message": f"client {client_ip} is not in allowed CIDR list",
                },
            )
            return False
        return True

    def _read_json_body(self):
        cl = self.headers.get("Content-Length", "0").strip()
        try:
            length = int(cl)
        except ValueError:
            raise ShimError(HTTPStatus.BAD_REQUEST, "BAD_LENGTH", "invalid Content-Length")
        if length == 0:
            return {}
        if length < 0 or length > 16384:
            raise ShimError(HTTPStatus.REQUEST_ENTITY_TOO_LARGE, "BODY_TOO_LARGE", "request body too large")
        raw = self.rfile.read(length)
        try:
            obj = json.loads(raw.decode("utf-8"))
        except Exception:
            raise ShimError(HTTPStatus.BAD_REQUEST, "INVALID_JSON", "request body must be valid JSON")
        if not isinstance(obj, dict):
            raise ShimError(HTTPStatus.BAD_REQUEST, "INVALID_JSON", "JSON root must be an object")
        return obj

    def do_OPTIONS(self):
        if not self._check_access():
            return
        self.send_response(HTTPStatus.NO_CONTENT)
        self._cors_headers()
        self.send_header("Content-Length", "0")
        self.end_headers()

    def do_GET(self):
        if not self._check_access():
            return
        path = urlparse(self.path).path.rstrip("/") or "/"
        try:
            if path == "/" and self.server.debug_ui:
                self._send_html(HTTPStatus.OK, DEBUG_HTML)
                return
            if path == "/api/v1/health":
                sock_path = os.path.join(find_panel_dir(), "lease.sock")
                shim_ready = False
                try:
                    query_status()
                    shim_ready = True
                except ShimError:
                    pass
                self._send_json(
                    HTTPStatus.OK,
                    {
                        "ok": True,
                        "shim_ready": shim_ready,
                        "lease_sock": sock_path,
                        "allow_cidrs": [str(n) for n in self.server.allow_nets],
                    },
                )
                return
            if path == "/api/v1/status":
                self._send_json(HTTPStatus.OK, query_status())
                return
            self._send_json(HTTPStatus.NOT_FOUND, {"ok": False, "error": "NOT_FOUND", "message": f"unknown path: {path}"})
        except ShimError as e:
            self._send_json(e.http_code, {"ok": False, "error": e.err_code, "message": e.message})

    def do_POST(self):
        if not self._check_access():
            return
        path = urlparse(self.path).path.rstrip("/")
        try:
            body = self._read_json_body()
            if path == "/api/v1/switch":
                target = body.get("target") or body.get("source") or ""
                wait_sec = float(body.get("wait", 0) or 0)
                self._send_json(HTTPStatus.OK, do_switch(target, wait_sec=wait_sec))
                return
            if path == "/api/v1/cycle":
                wait_sec = float(body.get("wait", 0) or 0)
                self._send_json(HTTPStatus.OK, do_cycle(wait_sec=wait_sec))
                return
            if path == "/api/v1/revoke":
                self._send_json(HTTPStatus.OK, do_revoke())
                return
            self._send_json(HTTPStatus.NOT_FOUND, {"ok": False, "error": "NOT_FOUND", "message": f"unknown path: {path}"})
        except (TypeError, ValueError) as e:
            self._send_json(HTTPStatus.BAD_REQUEST, {"ok": False, "error": "INVALID_PARAM", "message": str(e)})
        except ShimError as e:
            self._send_json(e.http_code, {"ok": False, "error": e.err_code, "message": e.message})


def main():
    raw_allow = os.environ.get("KOXIDE_API_ALLOW_CIDR", "").strip()
    try:
        allow_nets, has_non_loopback = parse_allow_cidrs(raw_allow)
    except ValueError as e:
        print(f"[koxide-api] ERROR: invalid KOXIDE_API_ALLOW_CIDR ({raw_allow!r}): {e}", file=sys.stderr, flush=True)
        sys.exit(2)
    bind = os.environ.get("KOXIDE_API_BIND", "").strip()
    if not bind:
        bind = "0.0.0.0" if has_non_loopback else "127.0.0.1"
    port = int(os.environ.get("KOXIDE_API_PORT", "8790"))
    debug_ui = os.environ.get("KOXIDE_API_DEBUG_UI", "1").strip() not in ("0", "false", "no")

    srv = ThreadingHTTPServer((bind, port), KoXideAPIHandler)
    srv.allow_nets = allow_nets
    srv.debug_ui = debug_ui
    cidrs_str = ",".join(str(n) for n in allow_nets)
    print(f"[koxide-api] listening on {bind}:{port} allow=[{cidrs_str}] debug_ui={int(debug_ui)} panel_dir={find_panel_dir()}", flush=True)
    if not has_non_loopback:
        print("[koxide-api] NOTE: KOXIDE_API_ALLOW_CIDR not configured; restricted to localhost only", flush=True)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        srv.server_close()


if __name__ == "__main__":
    main()
