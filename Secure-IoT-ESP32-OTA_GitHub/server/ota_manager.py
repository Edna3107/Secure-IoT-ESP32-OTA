import os, re, json, ssl, time, base64, hashlib, hmac, secrets, threading, subprocess, functools, shutil, tempfile, http.server
from flask import Flask, request, jsonify, send_from_directory, abort, session, redirect, render_template_string
import paho.mqtt.client as mqtt

# ====== CẤU HÌNH (sửa cho đúng máy) ======
HOST_IP   = os.environ.get("IOT_HOST_IP", "192.0.2.10")
MQTT_PORT = 8885
OTA_PORT  = 8443
WEB_PORT  = 5000
OTA_TIMEOUT = 60          # giây chờ node báo kết quả sau khi gửi lệnh (quá hạn chỉ cảnh báo, không coi là lỗi)
AUTO_MIN_GAP = 10         # giây tối thiểu giữa hai lần tự đóng/ngắt quạt
STALE_SEC = 20            # dữ liệu cũ hơn mức này thì chế độ tự động đứng yên
CERTS     = r"C:\mosquitto\certs"
CA        = CERTS + r"\ca.crt"
SRV_CERT  = CERTS + r"\server.crt"
SRV_KEY   = CERTS + r"\server.key"
CLI_CERT  = CERTS + r"\client-ota-manager.crt"     # CN=ota-manager (ACL theo CN)
CLI_KEY   = CERTS + r"\client-ota-manager.key"
OSSL      = r"C:\Program Files\Git\usr\bin\openssl.exe"
SIGN_KEY  = r"C:\mosquitto\thesis_ota_signing.key"
FAN_KEY   = r"C:\mosquitto\fan_ctrl_signing.key"      # khóa ký lệnh quạt (khác khóa ký OTA)
# ==========================================

BASE_URL = f"https://{HOST_IP}:{OTA_PORT}"
BASE   = os.path.dirname(os.path.abspath(__file__))
FW_DIR = os.path.join(BASE, "firmware")
HIST   = os.path.join(BASE, "history.json")
REG    = os.path.join(BASE, "registry.json")     # danh sách thiết bị đã đăng ký
os.makedirs(FW_DIR, exist_ok=True)

# API thử nghiệm (/api/update-presigned): mặc định TẮT. Bật khi thử:  set ENABLE_TEST_API=1
ENABLE_TEST_API = os.environ.get("ENABLE_TEST_API") == "1"

DEV_RE = re.compile(r"^[A-Za-z0-9_-]{1,40}$")
# Thẻ nhận dạng nhúng trong firmware: FWTAG|dev=<id>|ver=<N>|END
TAG_RE = re.compile(rb"FWTAG\|dev=([A-Za-z0-9_-]{1,40})\|ver=(\d+)\|END")
FW_RE  = re.compile(r"^fw_v(\d+)\.bin$")
lock = threading.Lock()

# Thiết bị đã đăng ký (lưu registry.json). Lần chạy đầu tiên mặc định có 2 node.
try:
    with open(REG, encoding="utf-8") as f:
        registered = set(json.load(f))
except Exception:
    registered = {"esp32-node-01", "esp32-node-02"}
devices = {d: {"online": False} for d in registered}


def save_reg():
    """Gọi khi đang giữ lock."""
    try:
        with open(REG, "w", encoding="utf-8") as f:
            json.dump(sorted(registered), f)
    except Exception:
        pass


pending = {}      # thiết bị -> lệnh OTA đang chờ kết quả (hiện "đang chờ" trên dashboard)
late_pending = {} # lệnh quá hạn OTA_TIMEOUT: không còn hiện "đang chờ", chỉ để xác nhận muộn
auto = {"enabled": False, "source": "esp32-node-01", "target": "esp32-node-02",
        "on": 30.0, "off": 28.0}
events = []
try:
    with open(HIST, encoding="utf-8") as f:
        events = json.load(f)
except Exception:
    events = []


def add_event(device, kind, msg):
    with lock:
        events.append({"t": time.time(), "device": device, "kind": kind, "msg": msg})
        del events[:-200]
        try:
            with open(HIST, "w", encoding="utf-8") as f:
                json.dump(events, f, ensure_ascii=False)
        except Exception:
            pass


def confirm_if_done(dev, fw):
    """Gọi khi đang giữ lock. Nếu node đang chạy version >= version đích của lệnh
    OTA đang chờ thì lệnh đó đã thành công: xóa nó và trả về. Lệnh mà lúc gửi node
    đã ở version đích hoặc cao hơn (dự kiến bị từ chối) thì không xác nhận bằng cách này."""
    if not isinstance(fw, int):
        return None
    for store in (pending, late_pending):
        p = store.get(dev)
        if p and fw >= p["ver"] and not (isinstance(p.get("from"), int) and p["from"] >= p["ver"]):
            return store.pop(dev)
    return None


def dev_dir(dev):
    return os.path.join(FW_DIR, dev)


def migrate_legacy():
    """fw_vN.bin cũ ở thư mục gốc -> firmware\\esp32-node-01\\"""
    for name in os.listdir(FW_DIR):
        p = os.path.join(FW_DIR, name)
        if os.path.isfile(p) and FW_RE.match(name):
            dst = dev_dir("esp32-node-01")
            os.makedirs(dst, exist_ok=True)
            shutil.move(p, os.path.join(dst, name))
            add_event("manager", "info", f"Chuyen {name} vao firmware/esp32-node-01/")


# ---------- MQTT ----------
def on_connect(c, ud, flags, rc, props=None):
    if rc.is_failure:
        add_event("manager", "error", f"MQTT that bai: {rc}")
        return
    for t in ("thesis/+/data", "thesis/+/status", "thesis/+/ota", "thesis/+/state"):
        c.subscribe(t, 1)
    add_event("manager", "info", "Da noi broker MQTT (mTLS)")


def on_message(c, ud, msg):
    parts = msg.topic.split("/")
    # Chỉ nhận thiết bị đã đăng ký: thiết bị đã xóa sẽ không tự hiện lại
    if len(parts) != 3 or not DEV_RE.match(parts[1]) or parts[1] not in registered:
        return
    dev, kind = parts[1], parts[2]
    text = msg.payload.decode("utf-8", errors="replace")[:500]
    if kind == "data":
        try:
            j = json.loads(text)
        except ValueError:
            return
        fw = j.get("fw")
        with lock:
            if dev not in registered:
                return
            d = devices.setdefault(dev, {"online": True})
            d.update(temp=j.get("temp"), hum=j.get("hum"), fw=fw,
                     last_seen=time.time())
            done = confirm_if_done(dev, fw)
            if done:
                d["ota_last"] = {"msg": f"OK: cap nhat len v{fw}", "ok": True, "t": time.time()}
        if done:
            add_event(dev, "ota", f"OK: cap nhat len v{fw} (node dang chay ban moi)")
    elif kind == "state":
        try:
            j = json.loads(text)
        except ValueError:
            return
        fan = j.get("fan")
        if fan not in (0, 1):
            return
        with lock:
            if dev not in registered:
                return
            d = devices.setdefault(dev, {})
            prev = d.get("fan")
            d.update(fan=fan, last_seen=time.time(), online=True)
            if j.get("fw") is not None:
                d["fw"] = j.get("fw")
        if prev != fan:
            add_event(dev, "fan", "Quat BAT" if fan else "Quat TAT")
    elif kind == "status":
        with lock:
            if dev not in registered:
                return
            d = devices.setdefault(dev, {})
            d["online"] = (text == "online")
            d.setdefault("last_seen", time.time())
    elif kind == "ota":
        if text.startswith("{"):
            try:
                fw = json.loads(text).get("fw")
            except ValueError:
                fw = None
            with lock:
                if dev not in registered:
                    return
                devices.setdefault(dev, {})["fw"] = fw
                done = confirm_if_done(dev, fw)
                if done:
                    devices[dev]["ota_last"] = {
                        "msg": f"OK: cap nhat len v{fw}", "ok": True, "t": time.time()}
            add_event(dev, "info", f"Node ket noi, firmware v{fw}")
            if done:
                add_event(dev, "ota",
                          f"OK: cap nhat len v{fw} (xac nhan khi node noi lai)")
        else:
            with lock:
                if dev not in registered:
                    return
                pending.pop(dev, None)
                late_pending.pop(dev, None)
                devices.setdefault(dev, {})["ota_last"] = {
                    "msg": text, "ok": text.startswith("OK"), "t": time.time()}
            add_event(dev, "ota", text)


def watcher():
    """Quá OTA_TIMEOUT giây mà node chưa báo: ghi cảnh báo (không coi là lỗi) và
    thôi hiện "đang chờ". Lệnh chuyển sang late_pending để node báo muộn vẫn được
    xác nhận thành công; dọn sau 10 phút."""
    while True:
        time.sleep(5)
        now = time.time()
        late = []
        with lock:
            for dev, p in list(pending.items()):
                if now - p["t"] > OTA_TIMEOUT:
                    late_pending[dev] = pending.pop(dev)
                    late.append((dev, p["ver"]))
            for dev, p in list(late_pending.items()):
                if now - p["t"] > 600:
                    del late_pending[dev]
        for dev, ver in late:
            add_event(dev, "warn",
                      f"Chua xac nhan OTA v{ver} sau {OTA_TIMEOUT}s "
                      "(node dang khoi dong lai hoac mat mang, se tu cap nhat khi node bao lai)")


def auto_loop():
    """Tự bật/tắt quạt theo nhiệt độ node nguồn (có trễ giữa hai ngưỡng)."""
    last_switch = 0.0
    while True:
        time.sleep(2)
        with lock:
            a = dict(auto)
            s = dict(devices.get(a["source"], {}))
            t = dict(devices.get(a["target"], {}))
        if not a["enabled"]:
            continue
        now = time.time()
        temp, fan = s.get("temp"), t.get("fan")
        if temp is None or fan not in (0, 1):
            continue
        if now - s.get("last_seen", 0) > STALE_SEC or now - t.get("last_seen", 0) > STALE_SEC:
            continue
        want = None
        if temp >= a["on"] and fan == 0:
            want = True
        elif temp <= a["off"] and fan == 1:
            want = False
        if want is None or now - last_switch < AUTO_MIN_GAP or not mq.is_connected():
            continue
        try:
            payload = make_fan_payload(a["target"], want)
        except Exception as e:
            add_event("manager", "error", f"Ky lenh quat that bai: {e}")
            continue
        mq.publish(f"thesis/{a['target']}/ctrl", payload, qos=1)
        last_switch = now
        add_event(a["target"], "auto",
                  f"Tu dong {'BAT' if want else 'TAT'} quat "
                  f"({a['source']} = {temp} C, nguong bat {a['on']} / tat {a['off']})")


# ---------- Ký firmware ----------
def sign(path, dev, ver):
    """Ký SHA256(firmware || "|dev=<id>|ver=<N>").
    Ràng buộc thiết bị và version vào chữ ký: không thể dùng lại bản cũ với
    số version giả, cũng không thể đưa firmware của node này sang node khác."""
    with open(path, "rb") as f:
        data = f.read() + f"|dev={dev}|ver={ver}".encode()
    fd, tmp = tempfile.mkstemp(suffix=".tosign")
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(data)
        r = subprocess.run([OSSL, "dgst", "-sha256", "-sign", SIGN_KEY, tmp],
                           capture_output=True)
    finally:
        os.remove(tmp)
    if r.returncode != 0:
        raise RuntimeError(r.stderr.decode(errors="replace"))
    return r.stdout


# ---------- Ký lệnh điều khiển quạt ----------
ctrl_lock = threading.Lock()
last_ctrl_ts = 0


def make_fan_payload(dev, on):
    """Lệnh quạt có chữ ký ECDSA.
    Chữ ký phủ: ctrl|dev=<id>|fan=<0/1>|ts=<epoch>
    ts luôn tăng nghiêm ngặt để node bác được gói bị phát lại."""
    global last_ctrl_ts
    with ctrl_lock:
        ts = max(int(time.time()), last_ctrl_ts + 1)
        last_ctrl_ts = ts
    fan = 1 if on else 0
    msg = f"ctrl|dev={dev}|fan={fan}|ts={ts}".encode()
    fd, tmp = tempfile.mkstemp(suffix=".tosign")
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(msg)
        r = subprocess.run([OSSL, "dgst", "-sha256", "-sign", FAN_KEY, tmp],
                           capture_output=True)
    finally:
        os.remove(tmp)
    if r.returncode != 0:
        raise RuntimeError(r.stderr.decode(errors="replace"))
    sig = base64.b64encode(r.stdout).decode()
    return json.dumps({"fan": fan, "ts": ts, "sig": sig})


# ---------- Server phát firmware (HTTPS, bắt buộc cert client) ----------
def peer_cn(sock):
    try:
        cert = sock.getpeercert()
        for rdn in cert.get("subject", ()):
            for k, v in rdn:
                if k == "commonName":
                    return v
    except Exception:
        pass
    return "?"


class FwHandler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, fmt, *args):
        try:
            add_event("server", "download", f"{peer_cn(self.request)}: {fmt % args}")
        except Exception:
            pass

    def _allowed(self):
        """Mỗi node chỉ được tải /<đúng CN của nó>/fw_vN.bin"""
        cn = peer_cn(self.request)
        parts = self.path.split("?")[0].lstrip("/").split("/")
        if len(parts) != 2 or parts[0] != cn or not FW_RE.match(parts[1]):
            add_event("server", "error", f"TU CHOI: {cn} yeu cau {self.path}")
            self.send_error(403, "Forbidden")
            return False
        return True

    def do_GET(self):
        if self._allowed():
            super().do_GET()

    def do_HEAD(self):
        if self._allowed():
            super().do_HEAD()


def start_fw_server():
    handler = functools.partial(FwHandler, directory=FW_DIR)
    httpd = http.server.ThreadingHTTPServer(("0.0.0.0", OTA_PORT), handler)
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(SRV_CERT, SRV_KEY)
    ctx.load_verify_locations(CA)
    ctx.verify_mode = ssl.CERT_REQUIRED
    httpd.socket = ctx.wrap_socket(httpd.socket, server_side=True)
    threading.Thread(target=httpd.serve_forever, daemon=True).start()


# ---------- Web API (chỉ nghe localhost) ----------
app = Flask(__name__)
app.config["MAX_CONTENT_LENGTH"] = 4 * 1024 * 1024

# ---------- Đăng nhập dashboard (form + session) ----------
# Mật khẩu lấy từ biến môi trường:  set DASH_PASS=matkhau_cua_ban
DASH_USER = os.environ.get("DASH_USER", "admin")
DASH_PASS = os.environ.get("DASH_PASS", "")
if not DASH_PASS:
    raise SystemExit("Chua dat bien moi truong DASH_PASS (vd: set DASH_PASS=matkhau)")

app.secret_key = secrets.token_hex(32)      # đổi mỗi lần chạy: restart là phải đăng nhập lại
app.config.update(SESSION_COOKIE_HTTPONLY=True,
                  SESSION_COOKIE_SAMESITE="Strict",
                  PERMANENT_SESSION_LIFETIME=8 * 3600)   # hết phiên sau 8 giờ

MAX_FAIL, LOCK_SEC = 5, 60
fails = {}   # ip -> (số lần sai, thời điểm hết khóa)

LOGIN_HTML = """<!DOCTYPE html>
<html lang="vi"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Đăng nhập</title>
<style>
:root{--bg:#f5faff;--surf:#fff;--ink:#263a52;--mu:#667f99;--line:#dcebf7;--bad:#c9244b;--btn:#9dcdf3;--btntx:#0e3556}
@media (prefers-color-scheme:dark){:root{--bg:#121b27;--surf:#1b2736;--ink:#e6f0fa;--mu:#9db4cc;--line:#2b3c50;--bad:#ff8aa5;--btn:#6fb0e6;--btntx:#0b2540}}
*{box-sizing:border-box}
body{margin:0;min-height:100vh;display:grid;place-items:center;background:var(--bg);color:var(--ink);font:15px/1.5 "Segoe UI",system-ui,sans-serif}
form{background:var(--surf);border:1px solid var(--line);border-radius:18px;padding:28px;width:min(340px,92vw)}
h1{font-size:20px;margin:0 0 4px}.sub{color:var(--mu);font-size:13.5px;margin:0 0 18px}
input{width:100%;font:inherit;padding:9px 12px;margin-bottom:12px;border-radius:10px;border:1px solid var(--line);background:var(--bg);color:var(--ink)}
button{width:100%;font:inherit;font-weight:600;padding:9px;border:0;border-radius:10px;background:var(--btn);color:var(--btntx);cursor:pointer}
.err{color:var(--bad);font-weight:600;font-size:13.5px;min-height:20px;margin-bottom:8px}
</style></head><body>
<form method="post" autocomplete="off">
  <h1>Giám sát IoT bảo mật</h1>
  <p class="sub">Đăng nhập để quản lý thiết bị</p>
  <input name="user" placeholder="Tên đăng nhập" autofocus required>
  <input name="pass" type="password" placeholder="Mật khẩu" required>
  <div class="err">{{ err }}</div>
  <button type="submit">Đăng nhập</button>
</form></body></html>"""


@app.route("/login", methods=["GET", "POST"])
def login():
    ip, err = request.remote_addr, ""
    if request.method == "POST":
        cnt, until = fails.get(ip, (0, 0))
        if time.time() < until:
            err = f"Sai nhiều lần, thử lại sau {int(until - time.time())} giây"
        else:
            u = request.form.get("user", "")
            pw = request.form.get("pass", "")
            ok = (hmac.compare_digest(u.encode(), DASH_USER.encode())
                  & hmac.compare_digest(pw.encode(), DASH_PASS.encode()))
            if ok:
                fails.pop(ip, None)
                session.clear()
                session["ok"] = True
                session.permanent = True
                add_event("dashboard", "info", f"Dang nhap thanh cong ({ip})")
                return redirect("/")
            cnt += 1
            if cnt >= MAX_FAIL:
                fails[ip] = (0, time.time() + LOCK_SEC)
                err = f"Sai {MAX_FAIL} lần, khóa {LOCK_SEC} giây"
            else:
                fails[ip] = (cnt, 0)
                err = "Sai tên đăng nhập hoặc mật khẩu"
            add_event("dashboard", "error", f"Dang nhap that bai ({ip})")
    return render_template_string(LOGIN_HTML, err=err)


@app.get("/logout")
def logout():
    session.clear()
    return redirect("/login")


@app.before_request
def require_login():
    if request.endpoint in ("login", "static") or session.get("ok"):
        return None
    if request.path.startswith("/api/"):
        return jsonify(error="chua dang nhap"), 401
    return redirect("/login")



def guard():
    if request.headers.get("X-Dashboard") != "1":
        abort(403)


_sha_cache = {}   # path -> (mtime, size, sha256 đầy đủ)


def sha_cached(p):
    st = os.stat(p)
    key = (st.st_mtime, st.st_size)
    c = _sha_cache.get(p)
    if c and c[0] == key:
        return c[1]
    with open(p, "rb") as f:
        h = hashlib.sha256(f.read()).hexdigest()
    _sha_cache[p] = (key, h)
    return h


def fw_list():
    out = []
    for dev in sorted(os.listdir(FW_DIR)):
        dp = dev_dir(dev)
        if not os.path.isdir(dp) or not DEV_RE.match(dev):
            continue
        for name in os.listdir(dp):
            m = FW_RE.match(name)
            if not m:
                continue
            p = os.path.join(dp, name)
            h = sha_cached(p)
            out.append({"device": dev, "ver": int(m.group(1)), "file": name,
                        "size": os.path.getsize(p), "sha256": h[:16],
                        "mtime": os.path.getmtime(p)})
    out.sort(key=lambda x: (x["device"], x["ver"]))
    return out


@app.get("/")
def index():
    return send_from_directory(BASE, "dashboard.html")


@app.get("/api/state")
def state():
    with lock:
        devs = json.loads(json.dumps(devices))
        pend = json.loads(json.dumps(pending))
        ev = list(events[-60:])
        au = dict(auto)
    return jsonify(devices=devs, pending=pend, events=ev[::-1], firmware=fw_list(),
                   auto=au, mqtt=mq.is_connected(), now=time.time())


# ----- Thêm / xóa thiết bị -----
@app.post("/api/device/add")
def device_add():
    guard()
    d = request.get_json(silent=True) or {}
    dev = str(d.get("device", "")).strip()
    if not DEV_RE.match(dev):
        return jsonify(error="ma thiet bi khong hop le (chu, so, - _ , toi da 40 ky tu)"), 400
    with lock:
        if dev in registered:
            return jsonify(error="thiet bi da ton tai"), 409
        registered.add(dev)
        devices.setdefault(dev, {"online": False})
        save_reg()
    add_event("manager", "info", f"Da them thiet bi {dev}")
    return jsonify(ok=True)


@app.post("/api/device/delete")
def device_delete():
    guard()
    d = request.get_json(silent=True) or {}
    dev = str(d.get("device", "")).strip()
    if not DEV_RE.match(dev):
        return jsonify(error="ma thiet bi khong hop le"), 400
    with lock:
        if dev not in registered:
            return jsonify(error="khong co thiet bi nay"), 404
        if auto["enabled"] and dev in (auto["source"], auto["target"]):
            return jsonify(error="thiet bi dang dung trong che do tu dong, hay tat truoc"), 409
        registered.discard(dev)
        devices.pop(dev, None)
        pending.pop(dev, None)
        late_pending.pop(dev, None)
        save_reg()
    shutil.rmtree(dev_dir(dev), ignore_errors=True)
    add_event("manager", "info", f"Da xoa thiet bi {dev} va firmware cua no")
    return jsonify(ok=True)


@app.post("/api/upload")
def upload():
    guard()
    f = request.files.get("file")
    ver = request.form.get("ver", "").strip()
    dev = request.form.get("device", "").strip()
    if not DEV_RE.match(dev):
        return jsonify(error="chua chon thiet bi"), 400
    with lock:
        known = dev in devices
    if not known:
        return jsonify(error="thiet bi chua duoc dang ky"), 404
    if not f or not ver.isdigit():
        return jsonify(error="can chon file .bin va nhap version (so nguyen >= 0)"), 400
    data = f.read()
    if len(data) < 1000 or data[0] != 0xE9:
        return jsonify(error="khong phai file firmware ESP32 (.ino.bin)"), 400
    # Ràng buộc version/thiết bị với nội dung file: firmware phải mang thẻ FWTAG
    # khớp với thiết bị và version người dùng khai.
    tags = set(TAG_RE.findall(data))
    if len(tags) != 1:
        return jsonify(error="firmware khong co the FWTAG hop le (hay build lai bang ma nguon moi)"), 400
    tdev, tver = next(iter(tags))
    if tdev.decode() != dev or int(tver) != int(ver):
        add_event("manager", "error",
                  f"TU CHOI upload: khai {dev} v{int(ver)} nhung file la {tdev.decode()} v{int(tver)}")
        return jsonify(error=f"file la {tdev.decode()} v{int(tver)}, khong khop voi {dev} v{int(ver)}"), 400
    os.makedirs(dev_dir(dev), exist_ok=True)
    path = os.path.join(dev_dir(dev), f"fw_v{int(ver)}.bin")
    if os.path.exists(path):
        return jsonify(error=f"{dev}/fw_v{int(ver)}.bin da ton tai, hay xoa ban cu truoc"), 409
    with open(path, "wb") as out:
        out.write(data)
    add_event("manager", "info", f"Tai len {dev}/fw_v{int(ver)}.bin ({len(data)} byte)")
    return jsonify(ok=True)


@app.post("/api/delete")
def delete_fw():
    guard()
    d = request.get_json(silent=True) or {}
    dev = str(d.get("device", ""))
    try:
        ver = int(d.get("ver", -1))
    except (TypeError, ValueError):
        ver = -1
    if not DEV_RE.match(dev) or ver < 0:
        return jsonify(error="thiet bi hoac version khong hop le"), 400
    with lock:
        busy = pending.get(dev, {}).get("ver") == ver
    if busy:
        return jsonify(error=f"v{ver} dang duoc dung cho mot lenh OTA chua xong"), 409
    path = os.path.join(dev_dir(dev), f"fw_v{ver}.bin")
    if not os.path.isfile(path):
        return jsonify(error=f"khong co {dev}/fw_v{ver}.bin"), 404
    os.remove(path)
    add_event("manager", "info", f"Da xoa {dev}/fw_v{ver}.bin")
    return jsonify(ok=True)


@app.post("/api/update")
def update():
    guard()
    d = request.get_json(silent=True) or {}
    dev = str(d.get("device", ""))
    try:
        ver = int(d.get("ver", -1))
    except (TypeError, ValueError):
        ver = -1
    if not DEV_RE.match(dev) or ver < 0:
        return jsonify(error="thieu thiet bi hoac version"), 400
    with lock:
        known = dev in devices
        cur = devices.get(dev, {}).get("fw")
    if not known:
        return jsonify(error="thiet bi chua duoc dang ky"), 404
    path = os.path.join(dev_dir(dev), f"fw_v{ver}.bin")
    if not os.path.isfile(path):
        return jsonify(error=f"chua co {dev}/fw_v{ver}.bin"), 404
    if not mq.is_connected():
        return jsonify(error="chua noi duoc broker MQTT"), 503
    try:
        sig = sign(path, dev, ver)
    except Exception as e:
        add_event("manager", "error", f"Ky that bai: {e}")
        return jsonify(error="ky firmware that bai, xem cua so ota_manager"), 500
    cmd = {"ver": ver, "url": f"{BASE_URL}/{dev}/fw_v{ver}.bin",
           "sig": base64.b64encode(sig).decode()}
    mq.publish(f"thesis/{dev}/cmd", json.dumps(cmd), qos=1)
    with lock:
        late_pending.pop(dev, None)
        pending[dev] = {"ver": ver, "t": time.time(), "from": cur}
    add_event(dev, "cmd", f"Da ky va gui lenh OTA len v{ver}")

    # Server KHÔNG chặn: chỉ cảnh báo, để node tự kiểm tra và tự báo kết quả.
    warn = None
    if isinstance(cur, int) and ver <= cur:
        warn = (f"node dang chay v{cur}, lenh v{ver} du kien bi node tu choi "
                "(server van gui de node tu kiem tra)")
        add_event(dev, "warn", "Canh bao: " + warn)
    return jsonify(ok=True, warn=warn)


@app.post("/api/update-presigned")
def update_presigned():
    if not ENABLE_TEST_API:
        abort(404)
    guard()
    dev = str(request.form.get("device", "")).strip()

    try:
        ver = int(request.form.get("ver", -1))
    except (TypeError, ValueError):
        ver = -1

    f = request.files.get("signature")

    if not DEV_RE.match(dev) or ver < 0:
        return jsonify(error="thieu thiet bi hoac version"), 400

    if not f:
        return jsonify(error="chua chon file chu ky"), 400

    with lock:
        known = dev in devices
        cur = devices.get(dev, {}).get("fw")

    if not known:
        return jsonify(error="thiet bi chua duoc dang ky"), 404

    path = os.path.join(dev_dir(dev), f"fw_v{ver}.bin")
    if not os.path.isfile(path):
        return jsonify(error="chua co firmware tren server"), 404

    if not mq.is_connected():
        return jsonify(error="chua noi duoc broker MQTT"), 503

    try:
        sig_text = f.read().decode("ascii").strip()
        sig = base64.b64decode(sig_text, validate=True)

        if len(sig) == 0:
            raise ValueError("chu ky rong")

    except Exception:
        return jsonify(error="file chu ky khong hop le"), 400

    cmd = {
        "ver": ver,
        "url": f"{BASE_URL}/{dev}/fw_v{ver}.bin",
        "sig": base64.b64encode(sig).decode("ascii")
    }

    info = mq.publish(
        f"thesis/{dev}/cmd",
        json.dumps(cmd),
        qos=1
    )

    if info.rc != mqtt.MQTT_ERR_SUCCESS:
        return jsonify(error="gui lenh MQTT that bai"), 503

    with lock:
        late_pending.pop(dev, None)
        pending[dev] = {
            "ver": ver,
            "t": time.time(),
            "from": cur
        }

    add_event(
        dev,
        "cmd",
        f"Da gui OTA v{ver} bang chu ky co san (khong ky lai)"
    )

    warn = None
    if isinstance(cur, int) and ver <= cur:
        warn = f"node dang chay v{cur}, lenh v{ver} co the bi tu choi"

    return jsonify(ok=True, warn=warn)


@app.post("/api/fan")
def fan_cmd():
    guard()
    d = request.get_json(silent=True) or {}
    dev = str(d.get("device", ""))
    on = bool(d.get("on"))
    if not DEV_RE.match(dev):
        return jsonify(error="thiet bi khong hop le"), 400
    with lock:
        has_fan = devices.get(dev, {}).get("fan") in (0, 1)
    if not has_fan:
        return jsonify(error="thiet bi nay khong co quat (hoac chua bao trang thai)"), 404
    if not mq.is_connected():
        return jsonify(error="chua noi duoc broker MQTT"), 503
    try:
        payload = make_fan_payload(dev, on)
    except Exception as e:
        add_event("manager", "error", f"Ky lenh quat that bai: {e}")
        return jsonify(error="ky lenh quat that bai, xem cua so ota_manager"), 500
    mq.publish(f"thesis/{dev}/ctrl", payload, qos=1)
    add_event(dev, "cmd", f"Dieu khien thu cong: {'BAT' if on else 'TAT'} quat")
    with lock:
        was_auto = auto["enabled"] and auto["target"] == dev
        if was_auto:
            auto["enabled"] = False
    if was_auto:
        add_event("manager", "info", "Tat che do tu dong vi co dieu khien thu cong")
    return jsonify(ok=True, auto_off=was_auto)


@app.post("/api/auto")
def set_auto():
    guard()
    d = request.get_json(silent=True) or {}
    try:
        on, off = float(d["on"]), float(d["off"])
    except (KeyError, TypeError, ValueError):
        return jsonify(error="nguong nhiet do khong hop le"), 400
    src, tgt = str(d.get("source", "")), str(d.get("target", ""))
    enabled = bool(d.get("enabled"))
    if not DEV_RE.match(src) or not DEV_RE.match(tgt):
        return jsonify(error="chua chon node nguon va node quat"), 400
    if on - off < 1:
        return jsonify(error="nguong BAT phai cao hon nguong TAT it nhat 1 do"), 400
    if enabled:
        with lock:
            ok_src = devices.get(src, {}).get("temp") is not None
            ok_tgt = devices.get(tgt, {}).get("fan") in (0, 1)
        if not ok_src or not ok_tgt:
            return jsonify(error="node nguon phai co nhiet do va node dich phai co quat"), 400
    with lock:
        auto.update(enabled=enabled, source=src, target=tgt, on=on, off=off)
    add_event("manager", "info",
              f"Che do tu dong: {'BAT' if enabled else 'TAT'} ({src} -> {tgt}, "
              f"bat {on} / tat {off})")
    return jsonify(ok=True)


if __name__ == "__main__":
    mq = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id="ota-manager")
    mq.tls_set(ca_certs=CA, certfile=CLI_CERT, keyfile=CLI_KEY)
    mq.on_connect = on_connect
    mq.on_message = on_message
    migrate_legacy()
    mq.connect_async(HOST_IP, MQTT_PORT, keepalive=30)
    mq.loop_start()
    start_fw_server()
    threading.Thread(target=watcher, daemon=True).start()
    threading.Thread(target=auto_loop, daemon=True).start()
    print(f"Firmware server: {BASE_URL}  |  Dashboard: http://127.0.0.1:{WEB_PORT}")
    print("API thu nghiem /api/update-presigned:", "BAT" if ENABLE_TEST_API else "TAT")
    app.run(host="127.0.0.1", port=WEB_PORT, debug=False, threaded=True)