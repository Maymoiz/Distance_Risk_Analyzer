/*
 * Distance Risk Analyzer dashboard
 * Live data from the Wokwi simulation over MQTT (no backend needed).
 *
 * Load order in index.html: mqtt.js (CDN), app.js, chart.js
 * chart.js must define updateChart(distanceCm) and may read `smoothing`.
 */

/* ---------- CONFIG ---------- */
const BROKER_URL        = "wss://broker.hivemq.com:8884/mqtt";
const TOPIC_PREFIX      = "maymoiz/distance-risk";   // must match TOPIC_PREFIX in sketch.ino
const STALE_AFTER_MS    = 4000;   // no data for this long = simulation not running
const ALERT_COOLDOWN_MS = 2000;
const MAX_EVENTS        = 50;
const MAX_HISTORY       = 100;

// Read by chart.js, so keep these names and keep them global
let alertThreshold = 50;
let smoothing = 0.3;

const alertSound = new Audio("https://actions.google.com/sounds/v1/alarms/beep_short.ogg");

function byId(id) { return document.getElementById(id); }
function setText(id, text) {
  const el = byId(id);
  if (el) el.innerText = text;
}

/* ---------- LOADER ---------- */
window.onload = () => {
  setTimeout(() => {
    byId("loader").style.display = "none";
  }, 1200);
};

/* ---------- THEME ---------- */
byId("themeToggle").onclick = () =>
  document.body.classList.toggle("light");

/* ---------- SETTINGS MODAL ---------- */
byId("settingsBtn").onclick = () =>
  byId("settingsModal").style.display = "flex";

byId("closeSettings").onclick = () =>
  byId("settingsModal").style.display = "none";

byId("saveSettings").onclick = () => {
  const threshold = parseInt(byId("thresholdInput").value, 10);
  const smooth = parseFloat(byId("smoothInput").value);
  if (!Number.isNaN(threshold)) alertThreshold = threshold;
  if (!Number.isNaN(smooth)) smoothing = smooth;
  byId("settingsModal").style.display = "none";
};

/* ---------- HISTORY DRAWER ---------- */
byId("historyBtn").onclick = () =>
  byId("historyDrawer").classList.toggle("open");

function loadHistory() {
  try {
    return JSON.parse(localStorage.getItem("history") || "[]");
  } catch {
    return [];
  }
}

let connectionHistory = loadHistory();

function renderHistory() {
  const list = byId("historyList");
  list.innerHTML = "";
  for (const h of connectionHistory.slice().reverse()) {   // newest first
    const item = document.createElement("li");
    item.textContent = `${h.time} — ${h.event}`;
    list.appendChild(item);
  }
}

function logHistory(event) {
  connectionHistory.push({ event, time: new Date().toLocaleString() });
  connectionHistory = connectionHistory.slice(-MAX_HISTORY);
  try {
    localStorage.setItem("history", JSON.stringify(connectionHistory));
  } catch { /* storage full or blocked: the in-memory list still works */ }
  renderHistory();
}

/* ---------- DEVICE STATUS BADGE ---------- */
function setStatus(status) {
  const badge = byId("deviceStatus");

  if (status === "online") {
    badge.className = "status-badge online";
    badge.textContent = "● Live";
  } else if (status === "waiting") {
    badge.className = "status-badge connecting";
    badge.textContent = "● Waiting for simulation";
  } else if (status === "connecting") {
    badge.className = "status-badge connecting";
    badge.textContent = "● Connecting...";
  } else {
    badge.className = "status-badge offline";
    badge.textContent = "● Disconnected";
  }
}

/* ---------- MQTT CONNECTION ---------- */
let mqttClient = null;
let brokerConnected = false;
let userDisconnected = true;
let lastTelemetryAt = 0;
let linkState = null;
let lastAlertAt = 0;

const LINK_HISTORY = {
  offline: "Disconnected from the broker",
  waiting: "Connected to the broker, waiting for the simulation (press Start in Wokwi)",
  live:    "Receiving live data from the simulation",
};

function refreshLink() {
  let next;
  if (!mqttClient || userDisconnected)                      next = "offline";
  else if (!brokerConnected)                                next = "connecting";
  else if (Date.now() - lastTelemetryAt > STALE_AFTER_MS)   next = "waiting";
  else                                                      next = "live";

  if (next === linkState) return;
  linkState = next;

  setStatus(next === "live" ? "online" : next);
  document.body.dataset.link = next;
  if (LINK_HISTORY[next]) logHistory(LINK_HISTORY[next]);
}

setInterval(refreshLink, 1000);

function connectMqtt() {
  if (typeof mqtt === "undefined") {
    console.error("mqtt.js failed to load: check the <script> tag before app.js.");
    setStatus("offline");
    return;
  }

  userDisconnected = false;
  const client = mqtt.connect(BROKER_URL, {
    clientId: "dra-dashboard-" + Math.random().toString(16).slice(2, 8),
    reconnectPeriod: 3000,
  });
  mqttClient = client;
  byId("connectBtn").textContent = "Disconnect";
  refreshLink();

  client.on("connect", () => {
    brokerConnected = true;
    client.subscribe(`${TOPIC_PREFIX}/#`);
    refreshLink();
  });

  client.on("close", () => {
    brokerConnected = false;
    refreshLink();
  });

  client.on("error", (err) => console.error("MQTT error:", err));

  client.on("message", (topic, payload) => {
    const text = payload.toString();

    if (topic === `${TOPIC_PREFIX}/status`) {
      // "offline" is the device's Last Will: react faster when the simulation stops.
      if (text === "offline") { lastTelemetryAt = 0; refreshLink(); }
      return;
    }

    let data;
    try {
      data = JSON.parse(text);
    } catch {
      return;   // ignore anything that is not valid JSON
    }

    if (topic === `${TOPIC_PREFIX}/telemetry`)   handleTelemetry(data);
    else if (topic === `${TOPIC_PREFIX}/events`) appendDeviceEvent(data);
  });
}

function disconnectMqtt() {
  userDisconnected = true;
  if (mqttClient) mqttClient.end(true);
  mqttClient = null;
  brokerConnected = false;
  lastTelemetryAt = 0;
  byId("connectBtn").textContent = "Connect";
  refreshLink();
}

byId("connectBtn").onclick = () => {
  if (mqttClient) disconnectMqtt();
  else connectMqtt();
};

/* ---------- RENDERING ---------- */
const ZONE_LABELS = { SAFE: "Safe", WARN: "Warning", HIGH: "High risk", ERROR: "Sensor error" };

function formatUptime(seconds) {
  return `${Math.floor(seconds / 60)}m ${seconds % 60}s`;
}

function playAlert() {
  const now = Date.now();
  if (now - lastAlertAt < ALERT_COOLDOWN_MS) return;
  lastAlertAt = now;
  alertSound.play().catch(() => { /* browsers block sound until the page has been clicked */ });
}

function handleTelemetry(d) {
  lastTelemetryAt = Date.now();
  refreshLink();

  const idle = d.state === "idle";        // the device is not measuring yet
  const measuring = !idle && d.distance >= 0;

  setText("distanceVal", idle ? "-- cm" : d.distance < 0 ? "NO ECHO" : d.distance + " cm");
  setText("pirVal",      idle ? "--" : d.present ? "MOTION" : "STILL");
  setText("stateVal",    d.state.toUpperCase());
  setText("zoneVal",     idle ? "--" : (ZONE_LABELS[d.zone] ?? d.zone));
  setText("totalVal",    d.total);
  setText("scoreVal",    d.score);
  setText("highVal",     d.high);
  setText("warningVal",  d.warning);
  setText("safeVal",     d.safe);
  setText("uptimeVal",   idle ? "--" : formatUptime(d.uptime));

  // For styling in style.css, e.g. body[data-zone="high"] { ... }
  document.body.dataset.state = d.state;
  document.body.dataset.zone  = idle ? "none" : String(d.zone).toLowerCase();

  if (measuring) {
    if (typeof updateChart === "function") updateChart(d.distance);
    if (d.state === "monitoring" && d.distance < alertThreshold) playAlert();
  }
}

function appendDeviceEvent(evt) {
  if (evt.event === "EMERGENCY") playAlert();   // not "EMERGENCY CLEARED"

  const list = byId("eventLog");
  if (!list) return;

  const item = document.createElement("li");
  item.textContent =
    `[${evt.time}] ${evt.event}: ${ZONE_LABELS[evt.zone] ?? evt.zone}, ` +
    `${evt.distance < 0 ? "no echo" : evt.distance + " cm"}, ` +
    `exposures ${evt.total}, score ${evt.score}`;
  item.dataset.event = String(evt.event).toLowerCase().replace(/\s+/g, "-");

  list.prepend(item);
  while (list.children.length > MAX_EVENTS) list.lastChild.remove();
}

/* ---------- START ---------- */
renderHistory();
connectMqtt();   // connect automatically; the button toggles it
