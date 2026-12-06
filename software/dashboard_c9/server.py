import argparse
import csv
import json
import os
import sqlite3
import threading
import time
from datetime import datetime

import serial
from flask import Flask, Response, jsonify, request

BASE = os.path.dirname(os.path.abspath(__file__))
DB_FILE = os.path.join(BASE, "wsn.db")
CSV_FILE = os.path.join(BASE, "..", "..", "hardware_and_logs", "log_server.csv")
os.makedirs(os.path.dirname(CSV_FILE), exist_ok=True)
OFFLINE_S = 30

FIELDS = ["pc_time", "node_id", "seq", "ts", "temp", "sensor_ok",
          "vbat", "flags", "src_addr", "dup"]

app = Flask(__name__)


def db_connect():
    conn = sqlite3.connect(DB_FILE, timeout=10)
    conn.row_factory = sqlite3.Row
    conn.execute("PRAGMA journal_mode=WAL")
    return conn


def db_init():
    conn = db_connect()
    conn.execute("""CREATE TABLE IF NOT EXISTS telemetry (
        id INTEGER PRIMARY KEY AUTOINCREMENT,
        pc_epoch REAL, pc_time TEXT,
        node_id INTEGER, seq INTEGER, ts INTEGER,
        temp REAL, sensor_ok INTEGER, vbat INTEGER,
        flags INTEGER, src_addr TEXT, dup INTEGER)""")
    conn.commit()
    conn.close()


def reader(port, baud):
    conn = db_connect()
    with open(CSV_FILE, "a", newline="", encoding="utf-8") as f:
        w = csv.DictWriter(f, fieldnames=FIELDS, extrasaction="ignore")
        if f.tell() == 0:
            w.writeheader()
        while True:
            try:
                ser = serial.Serial()
                ser.port, ser.baudrate, ser.timeout = port, baud, 1
                ser.dtr = False
                ser.rts = False
                ser.open()
                print(f"Da mo {port}")
                while True:
                    raw = ser.readline().decode("utf-8", errors="replace").strip()
                    i = raw.find("{")
                    if i < 0:
                        continue
                    try:
                        msg = json.loads(raw[i:])
                    except json.JSONDecodeError:
                        continue
                    if msg.get("type", "telemetry") != "telemetry":
                        continue
                    now = time.time()
                    msg["pc_time"] = datetime.fromtimestamp(now).isoformat(timespec="milliseconds")
                    w.writerow(msg)
                    f.flush()
                    conn.execute(
                        "INSERT INTO telemetry (pc_epoch, pc_time, node_id, seq, ts, temp,"
                        " sensor_ok, vbat, flags, src_addr, dup) VALUES (?,?,?,?,?,?,?,?,?,?,?)",
                        (now, msg["pc_time"], msg.get("node_id"), msg.get("seq"), msg.get("ts"),
                         msg.get("temp"), 1 if msg.get("sensor_ok") else 0, msg.get("vbat"),
                         msg.get("flags"), msg.get("src_addr"), msg.get("dup", 0)))
                    conn.commit()
            except Exception as e:
                print(f"Loi ({e!r}), thu lai sau 2 s...")
                time.sleep(2)


@app.route("/api/latest")
def api_latest():
    conn = db_connect()
    rows = conn.execute(
        "SELECT t.* FROM telemetry t JOIN "
        "(SELECT node_id, MAX(id) AS mid FROM telemetry GROUP BY node_id) m "
        "ON t.id = m.mid ORDER BY t.node_id").fetchall()
    conn.close()
    out = []
    for r in rows:
        d = dict(r)
        d["age_s"] = time.time() - d["pc_epoch"]
        d["online"] = d["age_s"] <= OFFLINE_S
        d["sensor_ok"] = bool(d["sensor_ok"])
        out.append(d)
    return jsonify(out)


@app.route("/api/history")
def api_history():
    node = request.args.get("node", type=int)
    limit = request.args.get("limit", default=100, type=int)
    conn = db_connect()
    rows = conn.execute(
        "SELECT pc_time, seq, temp, sensor_ok FROM telemetry WHERE node_id=? "
        "ORDER BY id DESC LIMIT ?", (node, limit)).fetchall()
    conn.close()
    return jsonify([dict(r) for r in rows][::-1])


INDEX = """<!doctype html><html lang="vi"><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>WSN Dashboard</title>
<style>
:root{--bg:#0f172a;--card:#1e293b;--line:#334155;--txt:#e2e8f0;--mut:#94a3b8;
--ok:#22c55e;--bad:#ef4444;--acc:#38bdf8}
*{box-sizing:border-box}
body{margin:0;background:var(--bg);color:var(--txt);
font-family:system-ui,-apple-system,"Segoe UI",sans-serif}
header{padding:20px 28px;border-bottom:1px solid var(--line);display:flex;
justify-content:space-between;align-items:center}
header h1{margin:0;font-size:20px}
header span{color:var(--mut);font-size:13px}
main{max-width:1000px;margin:0 auto;padding:24px 28px}
.cards{display:grid;grid-template-columns:repeat(auto-fill,minmax(230px,1fr));gap:16px}
.card{background:var(--card);border:1px solid var(--line);border-radius:14px;
padding:18px;cursor:pointer;transition:.15s}
.card:hover{border-color:var(--acc)}
.card.sel{border-color:var(--acc);box-shadow:0 0 0 1px var(--acc)}
.top{display:flex;justify-content:space-between;align-items:center}
.name{font-weight:600;font-size:16px}
.badge{font-size:11px;font-weight:700;padding:3px 10px;border-radius:99px}
.badge.on{background:rgba(34,197,94,.15);color:var(--ok)}
.badge.off{background:rgba(239,68,68,.15);color:var(--bad)}
.temp{font-size:44px;font-weight:700;margin:14px 0 10px}
.temp small{font-size:18px;color:var(--mut);font-weight:400}
.meta{display:flex;gap:16px;color:var(--mut);font-size:12px;flex-wrap:wrap}
.meta b{color:var(--txt)}
.panel{background:var(--card);border:1px solid var(--line);border-radius:14px;
padding:18px;margin-top:20px}
.ph{display:flex;justify-content:space-between;align-items:center;margin-bottom:10px}
.ph h3{margin:0;font-size:15px}
select{background:var(--bg);color:var(--txt);border:1px solid var(--line);
border-radius:8px;padding:6px 10px}
canvas{width:100%;height:300px;display:block}
.empty{color:var(--mut);text-align:center;padding:40px}
</style>
<header><h1>🌡️ WSN Zigbee · Giám sát nhiệt độ</h1><span id="clock"></span></header>
<main>
  <div class="cards" id="cards"><div class="empty">Đang chờ dữ liệu từ gateway...</div></div>
  <div class="panel">
    <div class="ph"><h3 id="ctitle">Biểu đồ nhiệt độ</h3>
      <label>Số mẫu <select id="lim"><option>50</option>
      <option selected>100</option><option>300</option></select></label></div>
    <canvas id="c"></canvas>
  </div>
</main>

<script>
let selNode = null;

function pick(id){ selNode = id; tick(); }

async function drawChart(){
  if (selNode === null) return;
  document.querySelector('#ctitle').textContent = 'Biểu đồ nhiệt độ · N' + selNode;
  const lim = document.querySelector('#lim').value;
  const h = await (await fetch(`/api/history?node=${selNode}&limit=${lim}`)).json();
  const cv = document.querySelector('#c'), g = cv.getContext('2d');
  const dpr = window.devicePixelRatio || 1;
  const W = cv.clientWidth, H = 300, L = 48, R = 14, T = 12, B = 30;
  cv.width = W * dpr; cv.height = H * dpr;
  g.setTransform(dpr, 0, 0, dpr, 0, 0);
  g.clearRect(0, 0, W, H);
  g.font = '12px system-ui, sans-serif';
  const pts = h.filter(p => p.sensor_ok && p.temp !== null)
               .map(p => ({t: new Date(p.pc_time).getTime(), v: p.temp}));
  if (pts.length < 2){
    g.fillStyle = '#94a3b8'; g.textAlign = 'center';
    g.fillText('Chưa đủ dữ liệu', W/2, H/2); return;
  }
  const t0 = pts[0].t, t1 = pts[pts.length-1].t;
  let vmin = Math.min(...pts.map(p => p.v)), vmax = Math.max(...pts.map(p => p.v));
  if (vmax - vmin < 1){ vmin -= 0.5; vmax += 0.5; }
  const pad = (vmax - vmin) * 0.15; vmin -= pad; vmax += pad;
  const X = t => L + (t - t0) / (t1 - t0 || 1) * (W - L - R);
  const Y = v => H - B - (v - vmin) / (vmax - vmin) * (H - T - B);
  g.strokeStyle = '#334155'; g.fillStyle = '#94a3b8'; g.lineWidth = 1;
  g.textAlign = 'right';
  for (let i = 0; i <= 4; i++){
    const v = vmin + (vmax - vmin) * i / 4, y = Math.round(Y(v)) + 0.5;
    g.beginPath(); g.moveTo(L, y); g.lineTo(W - R, y); g.stroke();
    g.fillText(v.toFixed(1), L - 8, y + 4);
  }
  g.textAlign = 'center';
  for (let i = 0; i <= 4; i++){
    const t = t0 + (t1 - t0) * i / 4;
    g.fillText(new Date(t).toLocaleTimeString('vi-VN'), X(t), H - 10);
  }
  const gr = g.createLinearGradient(0, T, 0, H - B);
  gr.addColorStop(0, 'rgba(56,189,248,0.35)'); gr.addColorStop(1, 'rgba(56,189,248,0)');
  g.beginPath();
  pts.forEach((p, i) => { i ? g.lineTo(X(p.t), Y(p.v)) : g.moveTo(X(p.t), Y(p.v)); });
  g.lineTo(X(t1), H - B); g.lineTo(X(t0), H - B); g.closePath();
  g.fillStyle = gr; g.fill();
  g.strokeStyle = '#38bdf8'; g.lineWidth = 2.5; g.lineJoin = 'round'; g.beginPath();
  pts.forEach((p, i) => { i ? g.lineTo(X(p.t), Y(p.v)) : g.moveTo(X(p.t), Y(p.v)); });
  g.stroke();
  const last = pts[pts.length-1];
  g.fillStyle = '#38bdf8'; g.beginPath(); g.arc(X(last.t), Y(last.v), 4, 0, 7); g.fill();
}

async function tick(){
  document.querySelector('#clock').textContent = new Date().toLocaleString('vi-VN');
  const d = await (await fetch('/api/latest')).json();
  if (d.length && selNode === null) selNode = d[0].node_id;
  const box = document.querySelector('#cards');
  if (d.length) box.innerHTML = d.map(n => {
    const t = (n.temp === null || !n.sensor_ok) ? '--' : n.temp.toFixed(1);
    return `<div class="card ${n.node_id===selNode?'sel':''}" onclick="pick(${n.node_id})">
      <div class="top"><span class="name">Nút N${n.node_id}</span>
      <span class="badge ${n.online?'on':'off'}">${n.online?'ONLINE':'OFFLINE'}</span></div>
      <div class="temp">${t}<small> °C</small></div>
      <div class="meta"><span>seq <b>${n.seq}</b></span>
      <span>Pin <b>${n.vbat}</b> mV</span>
      <span>Cảm biến <b>${n.sensor_ok?'OK':'LỖI'}</b></span>
      <span>Cập nhật <b>${n.age_s.toFixed(0)}</b> s trước</span></div></div>`;
  }).join('');
  drawChart();
}

document.querySelector('#lim').onchange = drawChart;
window.onresize = drawChart;
tick(); setInterval(tick, 2000);
</script></html>"""

@app.route("/")
def index():
    return Response(INDEX, mimetype="text/html")


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", required=True, help="vi du COM11")
    ap.add_argument("--baud", type=int, default=115200)
    args = ap.parse_args()
    db_init()
    threading.Thread(target=reader, args=(args.port, args.baud), daemon=True).start()
    app.run(host="0.0.0.0", port=5000, debug=False)