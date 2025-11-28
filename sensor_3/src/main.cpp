/* Smart Battery Monitor - Full Featured
   - ACS712-30A (66 mV/A)
   - Voltage divider: 20k (top) + 10k (bottom) => ratio = 3.0
   - SPIFFS CSV logging + download
   - Web dashboard with Chart.js live graphs
   - WiFi STA with fallback to AP
*/
//   Ganesh 88888888    Moto g64 5G 3743    bagwithbucket
#include <WiFi.h>
#include <WebServer.h>
#include <SPIFFS.h>
#include <Preferences.h>
#include <HTTPClient.h>
// -------------------- User Config --------------------
const char* STA_SSID = "Ganesh";   // your router SSID (change if needed)
const char* STA_PASS = "88888888";          // your router password (change if needed)

const char* AP_SSID  = "Smart_Monitor_AP";
const char* AP_PASS  = "smartmeter";

// Your Flask or API server URL
String serverUrl = "http://10.217.57.110:5000/predict";

// ADC / sensors
#define ACS_PIN         34   // ACS712 output -> GPIO34 (ADC1)
#define VOLT_PIN        35   // Voltage divider midpoint -> GPIO35 (ADC1)
const float ADC_MAX   = 4095.0;
const float VREF      = 3.3;

// Hardware constants
const float Rtop = 20000.0;    // 20k
const float Rbot = 10000.0;    // 10k
const float VOLT_RATIO = (Rtop + Rbot) / Rbot; // 3.0

// ACS712
const float ACS_SENS = 0.066; // V per A (66 mV/A)

// Sampling & smoothing
const int CURR_SAMPLES = 80;
const int VOLT_SAMPLES = 80;
const float BATTERY_ALPHA = 0.06; // EMA

// Detection thresholds & debounce
const float MOTOR_THRESHOLD = 0.08;   // A
const float LED_THRESHOLD   = 0.02;   // A
const float STANDBY_THRESHOLD = 0.05; // A (for power/energy)
const int DEBOUNCE_COUNT = 3;         // consecutive samples
const unsigned long SAMPLE_INTERVAL_MS = 300; // detection & logging interval

// CSV file path
const char* CSV_PATH = "/data.csv";

// -------------------- Globals --------------------
WebServer server(80);
Preferences prefs; // store zeroRaw persistently optionally

long zeroRaw = 0;            // ADC raw zero calibration (reads)
float batteryEMA = 0.0;      // smoothed battery voltage
double energy_Ws = 0.0;      // watt-seconds accumulated
unsigned long lastEnergyMillis = 0;

bool motorState = false;
bool ledState = false;
int stableMotor = 0;
int stableLED = 0;

String csvHeader = "Timestamp_s,Voltage_V,Current_A,Power_W,Motor,LED,energy_Wh\n";
unsigned long lastSampleMillis = 0;

// Handler prototypes (must be declared before setup because server.on uses them)
void handleRoot();
void handleGetData();
void handleDownloadCSV();
void handleResetEnergy();
void handleClearCSV();
void handleNotFound();
void handleGenerateBill(); // <<< ADDED prototype

// -------------------- Utilities --------------------
float readBattery();   // returns batt voltage (instant) and updates batteryEMA
float readCurrent();   // returns signed amps (positive = discharge/outwards)
void detectLoad(float currAbs);
void appendCSVRow(unsigned long ts_s, float batt, float curr, float power, bool motor, bool led, double energyWh);
bool ensureCSVExists();
String formatTimestampSec(unsigned long millisVal);

// -------------------- Setup --------------------
void setup() {
  Serial.begin(115200);
  delay(200);

  // ADC setup
  analogReadResolution(12);
  analogSetPinAttenuation(VOLT_PIN, ADC_11db);
  analogSetPinAttenuation(ACS_PIN, ADC_11db);

  // SPIFFS
  if (!SPIFFS.begin(true)) {
    Serial.println("SPIFFS mount failed!");
  } else {
    Serial.println("SPIFFS mounted.");
  }

  // Try to restore zeroRaw from preferences (optional)
  prefs.begin("monitor", false);
  zeroRaw = prefs.getLong("zeroRaw", 0);

  // WiFi: try station mode first, else fallback to AP
  Serial.print("Connecting to Wi-Fi SSID: ");
  Serial.println(STA_SSID);
  WiFi.begin(STA_SSID, STA_PASS);

  unsigned long start = millis();
  bool staConnected = false;
  while (millis() - start < 8000) {
    if (WiFi.status() == WL_CONNECTED) {
      staConnected = true;
      break;
    }
    delay(200);
    Serial.print(".");
  }
  if (staConnected) {
    Serial.println("\nConnected (STA). IP: " + WiFi.localIP().toString());
  } else {
    Serial.println("\nSTA connect failed. Starting AP: " + String(AP_SSID));
    WiFi.softAP(AP_SSID, AP_PASS);
    Serial.println("AP IP: " + WiFi.softAPIP().toString());
  }

  // Calibrate zero if not saved before (or if zeroRaw==0)
  if (zeroRaw == 0) {
    Serial.println("Calibrating ACS712 zero. Ensure NO LOAD for a few seconds...");
    long sum = 0;
    const int CAL_SAMPLES = 600;
    for (int i = 0; i < CAL_SAMPLES; ++i) {
      sum += analogRead(ACS_PIN);
      delay(2);
    }
    zeroRaw = sum / CAL_SAMPLES;
    prefs.putLong("zeroRaw", zeroRaw);
    Serial.print("Calibrated zeroRaw = "); Serial.println(zeroRaw);
  } else {
    Serial.print("Loaded saved zeroRaw = "); Serial.println(zeroRaw);
  }

  // Initialize EMA
  batteryEMA = readBattery();
  lastEnergyMillis = millis();
  lastSampleMillis = millis();

  // Create CSV if missing
  ensureCSVExists();

  // Web routes
  server.on("/", HTTP_GET, handleRoot);
  server.on("/getData", HTTP_GET, handleGetData);
  server.on("/download", HTTP_GET, handleDownloadCSV);
  server.on("/resetEnergy", HTTP_POST, handleResetEnergy);
  server.on("/clearCSV", HTTP_POST, handleClearCSV);
  server.on("/generateBill", HTTP_GET, handleGenerateBill);

  server.onNotFound(handleNotFound);

  server.begin();
  Serial.println("Web server started.");
}

// -------------------- Loop --------------------
void loop() {
  server.handleClient();

  unsigned long now = millis();
  if ((long)(now - lastSampleMillis) >= (long)SAMPLE_INTERVAL_MS) {
    lastSampleMillis = now;

    // read sensors
    float batt = readBattery();
    float ampsSigned = readCurrent();
    float currAbs = fabs(ampsSigned);

    // detection
    detectLoad(currAbs);

    // energy integration (use elapsed since lastEnergyMillis)
    unsigned long elapsedMs = now - lastEnergyMillis;
    if (elapsedMs > 0) {
      float powerW = (currAbs > STANDBY_THRESHOLD) ? (batt * currAbs) : 0.0;
      energy_Ws += (double)powerW * (double)elapsedMs / 1000.0;
      lastEnergyMillis = now;
    }

    // CSV log every SAMPLE_INTERVAL_MS (append)
    unsigned long ts_s = now / 1000;
    double energyWh = energy_Ws / 3600.0;
    appendCSVRow(ts_s, batt, ampsSigned, (float)((currAbs > STANDBY_THRESHOLD) ? (batt * currAbs) : 0.0),
                 motorState, ledState, energyWh);
  }
}

// -------------------- Sensor functions --------------------
float readBattery() {
  long sum = 0;
  int minv = INT_MAX, maxv = 0;
  for (int i = 0; i < VOLT_SAMPLES; ++i) {
    int r = analogRead(VOLT_PIN);
    sum += r;
    if (r < minv) minv = r;
    if (r > maxv) maxv = r;
    delay(2);
  }
  sum -= (minv + maxv);
  float avgRaw = (float)sum / (VOLT_SAMPLES - 2);

  // convert ADC -> volts
  float adcV = (avgRaw / ADC_MAX) * VREF;
  float batt = adcV * VOLT_RATIO;

  // guard: don't accept tiny spurious readings that will reset EMA too much
  if (avgRaw < 10) {
    return batteryEMA;
  }

  batteryEMA = BATTERY_ALPHA * batt + (1.0f - BATTERY_ALPHA) * batteryEMA;
  return batt;
}

float readCurrent() {
  const float NOISE_FLOOR = 0.03; // A
  long sum = 0;
  int minv = INT_MAX, maxv = 0;
  for (int i = 0; i < CURR_SAMPLES; ++i) {
    int r = analogRead(ACS_PIN);
    sum += r;
    if (r < minv) minv = r;
    if (r > maxv) maxv = r;
    delay(1);
  }
  sum -= (minv + maxv);
  float avgRaw = (float)sum / (CURR_SAMPLES - 2);

  float adcV = (avgRaw / ADC_MAX) * VREF;
  float zeroV = (zeroRaw / ADC_MAX) * VREF;
  float amps = (adcV - zeroV) / ACS_SENS; // signed

  if (fabs(amps) < NOISE_FLOOR) amps = 0.0;
  // debug print
  Serial.print("RAW:"); Serial.print(avgRaw);
  Serial.print(" Vout:"); Serial.print(adcV,3);
  Serial.print(" zeroV:"); Serial.print(zeroV,3);
  Serial.print(" I:"); Serial.println(amps,3);

  return amps;
}

// -------------------- Detection --------------------
void detectLoad(float currAbs) {
  // Priority: Motor > LED
  if (currAbs > MOTOR_THRESHOLD) {
    stableMotor++;
    stableLED = 0;
  } else if (currAbs > LED_THRESHOLD) {
    stableLED++;
    stableMotor = 0;
  } else {
    stableMotor = 0;
    stableLED = 0;
  }

  motorState = (stableMotor >= DEBOUNCE_COUNT);
  ledState   = (stableLED >= DEBOUNCE_COUNT);

  // If motor is detected, ensure LED state is false
  if (motorState) ledState = false;
}

// -------------------- CSV helpers --------------------
bool ensureCSVExists() {
  if (!SPIFFS.exists(CSV_PATH)) {
    File f = SPIFFS.open(CSV_PATH, FILE_WRITE);
    if (!f) {
      Serial.println("Failed to create CSV file!");
      return false;
    }
    f.print(csvHeader);
    f.close();
    return true;
  }
  // if exists but empty, write header
  File fcheck = SPIFFS.open(CSV_PATH, FILE_READ);
  if (!fcheck) return false;
  if (fcheck.size() == 0) {
    fcheck.close();
    File f = SPIFFS.open(CSV_PATH, FILE_WRITE);
    f.print(csvHeader);
    f.close();
  } else fcheck.close();
  return true;
}

void appendCSVRow(unsigned long ts_s, float batt, float curr, float power, bool motor, bool led, double energyWh) {
  // Append small rows; open/close each time to be robust
  File f = SPIFFS.open(CSV_PATH, FILE_APPEND);
  if (!f) {
    Serial.println("Failed to open CSV for append");
    return;
  }
  String row = String(ts_s) + "," +
               String(batt, 3) + "," +
               String(curr, 4) + "," +
               String(power, 4) + "," +
               String(motor ? "1" : "0") + "," +
               String(led ? "1" : "0") + "," +
               String(energyWh, 6) + "\n";
  f.print(row);
  f.close();
}

// -------------------- Web Handlers --------------------
void handleRoot() {
  String page = R"rawliteral(
<!doctype html>
<html>
<head>
  <meta charset="utf-8">
  <meta name="viewport" content="width=device-width,initial-scale=1">
  <title>Smart Battery Monitor</title>
  <style>
    body{font-family:Arial,Helvetica,sans-serif;margin:12px;color:#222}
    .row{display:flex;gap:12px;flex-wrap:wrap}
    .card{padding:12px;border-radius:8px;box-shadow:0 1px 6px rgba(0,0,0,0.08);min-width:180px}
    .val{font-size:1.4rem;font-weight:600}
    .small{font-size:0.85rem;color:#666}
    .btn{padding:8px 12px;border-radius:6px;border:none;cursor:pointer}
    .btn-primary{background:#2d89ef;color:#fff}
    .btn-danger{background:#e03b3b;color:#fff}
    #charts{display:grid;grid-template-columns:1fr;gap:12px;margin-top:12px}
    canvas{background:#fff;border-radius:6px;padding:6px}
    .status-on{color:green;font-weight:700}
    .status-off{color:gray}
    /* Navbar styling */
    .navbar{
      background:#000;padding:12px;border-radius:6px;
      display:flex;align-items:center;justify-content:space-between;
    }
    .navbar a{
      color:white;text-decoration:none;margin-right:18px;font-size:16px;
    }
    .navbar a:hover{color:#2d89ef;}
    .nav-btn{
      background:#2d89ef;color:white;border:none;padding:6px 12px;
      border-radius:6px;cursor:pointer;font-size:15px;font-weight:600;margin-right:18px;
    }
  </style>
  <script src="https://cdn.jsdelivr.net/npm/chart.js"></script>
</head>
<body>

<!-- ✅ NEW-NAVBAR -->
<nav class="navbar">
  <div style="font-size:20px;font-weight:bold;color:white;">
    Smart Energy Meter
  </div>

  <div>
    <a href="/">Dashboard</a>
    <a href="/download">Download CSV</a>

    <button class="nav-btn"
      onclick="window.open('http://10.217.57.110:5000/predict','_blank')">
      Bill Predict
    </button>
    <button id="generateBillBtn">Generate Bill</button>

<script>
document.addEventListener('DOMContentLoaded', function() {
  const btn = document.getElementById("generateBillBtn");
  if(btn) {
    btn.addEventListener("click", function() {
      console.log("GenerateBill clicked - sending request to /generateBill");
      fetch("/generateBill")
        .then(res => res.json())
        .then(data => {
          console.log("GenerateBill response:", data);
          alert(
            "Energy Used: " + data.usedWh.toFixed(2) + " Wh\n" +
            "Bill Amount: ₹" + data.bill.toFixed(2) + "\n" +
            "Total Meter Reading: " + data.totalWh.toFixed(2) + " Wh"
          );
        })
        .catch(err => {
          console.error("GenerateBill fetch error:", err);
          alert("Failed to generate bill. See console for details.");
        });
    });
  } else {
    console.warn("generateBillBtn not found in DOM");
  }
});
</script>

    <span style="color:#ffeb3b;font-size:15px;font-weight:bold;">
      Status: <span id="statusText">Connected</span>
    </span>
  </div>
</nav>


<div class="row">
  <div class="card">
    <div class="small">Battery (instant)</div>
    <div id="batt" class="val">-- V</div>
    <div class="small">Battery (avg)</div>
    <div id="battAvg" class="small">-- V</div>
  </div>
  <div class="card">
    <div class="small">Current</div>
    <div id="current" class="val">-- A</div>
    <div class="small">Power</div>
    <div id="power" class="small">-- W</div>
  </div>
  <div class="card">
    <div class="small">Energy</div>
    <div id="energy" class="val">-- Wh</div>
    <div class="small">Load</div>
    <div id="load" class="small">--</div>
  </div>
  <div class="card">
    <div style="display:flex;gap:8px;flex-direction:column">
      <a href="/download"><button class="btn btn-primary">Download CSV</button></a>
      <button class="btn" onclick="resetEnergy()">Reset Energy</button>
      <button class="btn btn-danger" onclick="clearCSV()">Clear CSV</button>
      <div style="height:8px"></div>
      <div class="small">CSV stored on device SPIFFS: /data.csv</div>
    </div>
  </div>
</div>

<div id="charts">
  <div class="card"><canvas id="voltChart" height="120"></canvas></div>
  <div class="card"><canvas id="currChart" height="120"></canvas></div>
  <div class="card"><canvas id="powerChart" height="120"></canvas></div>
</div>

<footer class="text-center text-light py-2" style="background:#111; position:fixed; bottom:0; width:100%;">
  <span style="font-size: 14px;">Smart Energy Meter © 2025 | Developed by Anjani 🌱⚡</span>
</footer>

<script>
let voltChart, currChart, powerChart;
let maxPoints = 40;

function buildCharts() {
  const vctx = document.getElementById('voltChart').getContext('2d');
  voltChart = new Chart(vctx, {
    type:'line', data:{labels:[], datasets:[{label:'Voltage (V)',data:[],fill:false,tension:0.2}]},
    options:{animation:false,scales:{y:{beginAtZero:false}}}
  });

  const cctx = document.getElementById('currChart').getContext('2d');
  currChart = new Chart(cctx, {
    type:'line', data:{labels:[], datasets:[{label:'Current (A)',data:[],fill:false,tension:0.2}]},
    options:{animation:false,scales:{y:{beginAtZero:true}}}
  });

  const pctx = document.getElementById('powerChart').getContext('2d');
  powerChart = new Chart(pctx, {
    type:'line', data:{labels:[], datasets:[{label:'Power (W)',data:[],fill:false,tension:0.2}]},
    options:{animation:false,scales:{y:{beginAtZero:true}}}
  });
}

function pushPoint(chart, label, value) {
  chart.data.labels.push(label);
  chart.data.datasets[0].data.push(value);
  while (chart.data.labels.length > maxPoints) {
    chart.data.labels.shift();
    chart.data.datasets[0].data.shift();
  }
  chart.update('none');
}

async function fetchData() {
  try {
    const res = await fetch('/getData');
    const j = await res.json();
    document.getElementById('batt').innerText = j.voltage.toFixed(2) + ' V';
    document.getElementById('battAvg').innerText = j.voltageAvg.toFixed(2) + ' V';
    document.getElementById('current').innerText = j.current.toFixed(3) + ' A';
    document.getElementById('power').innerText = j.power.toFixed(3) + ' W';
    document.getElementById('energy').innerText = j.energyWh.toFixed(4) + ' Wh';
    let load = 'None';
    if (j.motor) load = 'Motor';
    else if (j.led) load = 'LED';
    document.getElementById('load').innerHTML = '<span class="'+(j.motor?'status-on':'status-off')+'">'+load+'</span>';

    const ts = new Date().toLocaleTimeString();
    pushPoint(voltChart, ts, j.voltage);
    pushPoint(currChart, ts, j.current);
    pushPoint(powerChart, ts, j.power);

  } catch (e) {
    console.error('fetch error', e);
  }
}

function resetEnergy() {
  fetch('/resetEnergy', {method:'POST'}).then(()=>{ console.log('energy reset'); });
}

function clearCSV() {
  if (!confirm('Clear CSV contents on device?')) return;
  fetch('/clearCSV', {method:'POST'}).then(()=>{ console.log('CSV cleared'); });
}

buildCharts();
setInterval(fetchData, 1500);
fetchData();
function getCurrentBill() {
  fetch("/current_bill")
    .then(res => res.json())
    .then(data => {
      const box = document.getElementById("result");
      if(data.current_bill !== undefined){
        box.innerHTML = `
          ⚡ <b>Current Bill:</b> ₹${data.current_bill.toFixed(2)}<br>
          🔋 <b>Total Energy Used:</b> ${data.total_energy_kWh.toFixed(4)} kWh
          <br>📌 Records: ${data.records}
        `;
      } else {
        box.innerHTML = "⚠ " + data.error;
      }
      box.style.display = "block";
    });
}

</script>

</body>
</html>
)rawliteral";

  server.send(200, "text/html", page);
}

void handleGetData() {
  float battInst = readBattery();
  float battAvg = batteryEMA;
  float curr = readCurrent();
  float power = (fabs(curr) > STANDBY_THRESHOLD) ? (battAvg * fabs(curr)) : 0.0;
  double energyWh = energy_Ws / 3600.0;

  String json = "{";
  json += "\"voltage\":" + String(battInst, 4) + ",";
  json += "\"voltageAvg\":" + String(battAvg, 4) + ",";
  json += "\"current\":" + String(curr, 5) + ",";
  json += "\"power\":" + String(power, 5) + ",";
  json += "\"energyWh\":" + String(energyWh, 6) + ",";
  json += "\"motor\":" + String(motorState ? "true" : "false") + ",";
  json += "\"led\":" + String(ledState ? "true" : "false");
  json += "}";

  server.send(200, "application/json", json);
}

void handleDownloadCSV() {
  if (!SPIFFS.exists(CSV_PATH)) {
    server.send(404, "text/plain", "CSV file not found");
    return;
  }

  File file = SPIFFS.open(CSV_PATH, FILE_READ);
  server.streamFile(file, "text/csv");
  file.close();
}

void handleResetEnergy() {
  energy_Ws = 0.0;
  server.send(200, "text/plain", "Energy reset OK");
}

void handleClearCSV() {
  if (SPIFFS.remove(CSV_PATH)) {
    ensureCSVExists();
    server.send(200, "text/plain", "CSV cleared OK");
  } else {
    server.send(500, "text/plain", "CSV clear FAILED");
  }
}

void handleNotFound() {
  server.send(404, "text/plain", "404 Not Found");
}

float getLastBilledEnergy() {
  if (!SPIFFS.exists("/last_bill.txt")) {
    File file = SPIFFS.open("/last_bill.txt", FILE_WRITE);
    file.print("0");
    file.close();
    return 0;
  }

  File file = SPIFFS.open("/last_bill.txt", FILE_READ);
  float value = file.readString().toFloat();
  file.close();
  return value;
}
void saveLastBilledEnergy(float val) {
  File file = SPIFFS.open("/last_bill.txt", FILE_WRITE);
  file.print(String(val, 6));
  file.close();
}

void handleGenerateBill() {
  float currentEnergyWh = energy_Ws / 3600.0;  // stored energy → Wh
  float lastBilledWh = getLastBilledEnergy();
  float diffWh = currentEnergyWh - lastBilledWh;

  if (diffWh < 0) diffWh = 0; // safety check

  float pricePerWh = 0.002; // ₹2/unit (1 unit = 1000Wh)
  float billAmount = diffWh * pricePerWh;

  saveLastBilledEnergy(currentEnergyWh);

  // Debug print to Serial for easier troubleshooting
  Serial.printf("GenerateBill: last=%.6f Wh current=%.6f Wh diff=%.6f Wh bill=%.2f\n",
                lastBilledWh, currentEnergyWh, diffWh, billAmount);

  String json = "{";
  json += "\"usedWh\":" + String(diffWh, 4) + ",";
  json += "\"bill\":" + String(billAmount, 2) + ",";
  json += "\"totalWh\":" + String(currentEnergyWh, 4);
  json += "}";

  server.send(200, "application/json", json);
}


void sendPrediction(float V, float I, float powerW, float hoursPerDay, float motorRatio, float tariff) {
  if (WiFi.status() != WL_CONNECTED) return;
  HTTPClient http;
  http.begin(serverUrl);
  http.addHeader("Content-Type", "application/json");
  String payload = "{";
  payload += "\"avg_voltage\":" + String(V,2) + ",";
  payload += "\"avg_current\":" + String(I,3) + ",";
  payload += "\"avg_power\":" + String(powerW,3) + ",";
  payload += "\"usage_hours_per_day\":" + String(hoursPerDay,2) + ",";
  payload += "\"load_motor_ratio\":" + String(motorRatio,2) + ",";
  payload += "\"tariff\":" + String(tariff,2);
  payload += "}";
  int code = http.POST(payload);
  if (code == 200) {
    String resp = http.getString();
    Serial.println("Server resp: " + resp);
  } else {
    Serial.println("HTTP error: " + String(code));
  }
  http.end();
}
