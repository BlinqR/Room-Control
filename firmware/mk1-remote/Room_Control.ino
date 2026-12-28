#define WIFI_SSID     ""
#define WIFI_PASSWORD ""
#define WIFI_EAP_USER ""   // campus login username (WPA2-Enterprise). Leave empty for normal WiFi

// EMQX Cloud (Serverless)
#define MQTT_HOST     ""   // deployment address, like xxxx.ala.eu-central-1.emqxsl.com
#define MQTT_USER     ""
#define MQTT_PASSWORD ""
#define MQTT_TOPIC    "room-control"   // must match the dashboard

#define UI_PASSWORD   ""   // local dashboard password (username is admin). Empty = no password

#include <ESP32Servo.h>
#include <IRremote.h>

#include <WiFi.h>
#include <WebServer.h>
#include <WiFiClientSecure.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>

#include <time.h>
#include <sys/time.h>

#include <Preferences.h>
Preferences prefs;

//Lights servo motor
Servo lightServo;
Servo acServo;


#define motionSensor 35
#define lightServoPin 33
#define button 21
#define IRrecieverPin 34
#define ACServoPin 32

//7 Segment pins
#define A 5
#define B 17
#define C 16
#define D 0
#define E 4
#define F 18
#define G 19

//Debugging LEDs
#define GLED 2
#define RLED 15

bool lightOn;
bool inRoom;
bool acOn;
unsigned long lastACPress = 0;
bool acPending = false;                     // a toggle was sent and the AC hasn't applied it yet
const unsigned long AC_DELAY_MS = 3300;     // how long the AC takes to apply a toggle

//WIFI
const char* ssid = WIFI_SSID;
const char* password = WIFI_PASSWORD;

// ---------------- Time config (set from the /time page, saved to flash) ----------------
const char* ntpServer = "pool.ntp.org";
int tzOffsetMin = 120;   // timezone offset from UTC in minutes (Cairo standard time = UTC+2)
bool dstOn = false;      // adds 1 hour when on (Cairo summer time = UTC+2 with DST on)

// Timezone offsets offered on the settings page, in minutes
const int tzOffsets[] = {
  -720, -660, -600, -570, -540, -480, -420, -360, -300, -240, -210, -180, -120, -60,
  0, 60, 120, 180, 210, 240, 270, 300, 330, 345, 360, 390, 420, 480, 525, 540, 570,
  600, 630, 660, 720, 765, 780, 840
};
const int TZ_COUNT = sizeof(tzOffsets) / sizeof(tzOffsets[0]);

bool timeSynced = false;

// Lockdown state, shared with the web page
bool remoteLockdown = false;     // start requested from the web page
bool cancelLockdownReq = false;  // cancel requested from the web page
bool lockdownActive = false;     // countdown currently running
int lockdownCount = -1;          // number currently on the 7 segment
int lockdownResult = 0;          // 0 = none yet, 1 = finished, 2 = cancelled, 3 = deactivated (web or button)

// ---------------- Routines ----------------
struct Routine
{
  uint8_t hour;     // 0-23
  uint8_t minute;   // 0-59
  uint8_t days;     // bit 0 = Sun ... bit 6 = Sat (same numbering as tm_wday)
  uint8_t action;   // 1 = lights on, 0 = lights off
  uint8_t enabled;
};

const int MAX_ROUTINES = 10;
Routine routines[MAX_ROUTINES];
int routineCount = 0;
int lastRoutineMinute = -1;

const char* dayNames[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
const char* monthNames[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };

// Who asked for the current lockdown / cancel (shown in the activity log)
const char* lockdownBy = "web";
const char* cancelBy = "web";

// ---------------- Activity log (kept in RAM, cleared on restart) ----------------
struct LogEntry
{
  time_t sec;   // 0 = time wasn't synced yet
  uint16_t ms;
  char msg[48];
};

const int LOG_SIZE = 40;
LogEntry logs[LOG_SIZE];
int logCount = 0;
int logNext = 0;
bool logChanged = false;

void writeLog(struct timeval tv, const char* fmt, va_list args)
{
  LogEntry &e = logs[logNext];
  e.sec = timeSynced ? tv.tv_sec : 0;
  e.ms = tv.tv_usec / 1000;
  vsnprintf(e.msg, sizeof(e.msg), fmt, args);
  Serial.println(e.msg);

  logNext = (logNext + 1) % LOG_SIZE;
  if (logCount < LOG_SIZE) logCount++;
  logChanged = true;
}

void addLog(const char* fmt, ...)
{
  struct timeval tv;
  gettimeofday(&tv, NULL);
  va_list args;
  va_start(args, fmt);
  writeLog(tv, fmt, args);
  va_end(args);
}

// Same as addLog, but stamped with an earlier time
void addLogAt(struct timeval tv, const char* fmt, ...)
{
  va_list args;
  va_start(args, fmt);
  writeLog(tv, fmt, args);
  va_end(args);
}

// "Mon 1 Dec, 11:42:07.123 PM"
String logTime(LogEntry &e)
{
  if (e.sec == 0) return "Before time sync";
  struct tm t;
  localtime_r(&e.sec, &t);
  int h12 = t.tm_hour % 12;
  if (h12 == 0) h12 = 12;
  char buf[40];
  snprintf(buf, sizeof(buf), "%s %d %s, %d:%02d:%02d.%03d %s", dayNames[t.tm_wday], t.tm_mday, monthNames[t.tm_mon],
           h12, t.tm_min, t.tm_sec, e.ms, t.tm_hour >= 12 ? "PM" : "AM");
  return String(buf);
}

// Newest first: [{"t":"...","m":"..."}]
String logJson()
{
  String out = "[";
  for (int k = 0; k < logCount; k++)
  {
    LogEntry &e = logs[(logNext - 1 - k + LOG_SIZE) % LOG_SIZE];
    if (k > 0) out += ",";
    out += "{\"t\":\"" + logTime(e) + "\",\"m\":\"" + String(e.msg) + "\"}";
  }
  return out + "]";
}

// Logs how long each motion pulse lasts while a lockdown is running or the room is locked
bool motionHigh = false;
bool logPulse = false;
unsigned long motionStart = 0;
struct timeval motionStartTv;

void watchMotion()
{
  bool m = digitalRead(motionSensor);
  if (m && !motionHigh)
  {
    motionHigh = true;
    motionStart = millis();
    gettimeofday(&motionStartTv, NULL);
    logPulse = lockdownActive || !inRoom;
  }
  else if (!m && motionHigh)
  {
    motionHigh = false;
    if (logPulse) addLogAt(motionStartTv, "Motion pulse: %lu ms", millis() - motionStart);
  }
}

WebServer server(80);

// ---------------- MQTT ----------------
// EMQX Cloud Serverless uses DigiCert Global Root G2
const char* rootCA = R"(-----BEGIN CERTIFICATE-----
MIIDjjCCAnagAwIBAgIQAzrx5qcRqaC7KGSxHQn65TANBgkqhkiG9w0BAQsFADBh
MQswCQYDVQQGEwJVUzEVMBMGA1UEChMMRGlnaUNlcnQgSW5jMRkwFwYDVQQLExB3
d3cuZGlnaWNlcnQuY29tMSAwHgYDVQQDExdEaWdpQ2VydCBHbG9iYWwgUm9vdCBH
MjAeFw0xMzA4MDExMjAwMDBaFw0zODAxMTUxMjAwMDBaMGExCzAJBgNVBAYTAlVT
MRUwEwYDVQQKEwxEaWdpQ2VydCBJbmMxGTAXBgNVBAsTEHd3dy5kaWdpY2VydC5j
b20xIDAeBgNVBAMTF0RpZ2lDZXJ0IEdsb2JhbCBSb290IEcyMIIBIjANBgkqhkiG
9w0BAQEFAAOCAQ8AMIIBCgKCAQEAuzfNNNx7a8myaJCtSnX/RrohCgiN9RlUyfuI
2/Ou8jqJkTx65qsGGmvPrC3oXgkkRLpimn7Wo6h+4FR1IAWsULecYxpsMNzaHxmx
1x7e/dfgy5SDN67sH0NO3Xss0r0upS/kqbitOtSZpLYl6ZtrAGCSYP9PIUkY92eQ
q2EGnI/yuum06ZIya7XzV+hdG82MHauVBJVJ8zUtluNJbd134/tJS7SsVQepj5Wz
tCO7TG1F8PapspUwtP1MVYwnSlcUfIKdzXOS0xZKBgyMUNGPHgm+F6HmIcr9g+UQ
vIOlCsRnKPZzFBQ9RnbDhxSJITRNrw9FDKZJobq7nMWxM4MphQIDAQABo0IwQDAP
BgNVHRMBAf8EBTADAQH/MA4GA1UdDwEB/wQEAwIBhjAdBgNVHQ4EFgQUTiJUIBiV
5uNu5g/6+rkS7QYXjzkwDQYJKoZIhvcNAQELBQADggEBAGBnKJRvDkhj6zHd6mcY
1Yl9PMWLSn/pvtsrF9+wX3N3KjITOYFnQoQj8kVnNeyIv/iPsGEMNKSuIEyExtv4
NeF22d+mQrvHRAiGfzZ0JFrabA0UWTW98kndth/Jsw1HKj2ZL7tcu7XUIOGZX1NG
Fdtom/DzMNU+MeKNhJ7jitralj41E6Vf8PlwUHBHQRFXGU7Aj64GxJUTFy8bJZ91
8rGOmaFvE7FBcf6IKshPECBV1/MUReXgRPTqh5Uykw7+U0b6LJ3/iyK5S9kJRaTe
pLiaWN0bfVKfjllDiIGknibVb63dDcY3fe0Dkhvld1927jyNxF1WW6LZZm6zNTfl
MrY=
-----END CERTIFICATE-----
)";

WiFiClientSecure net;
PubSubClient mqtt(net);
bool remoteOn = true;   // false = local mode: no MQTT, only the board's own page (saved in flash)
String lastState;
unsigned long lastMqttTry = 0;
unsigned long lastStateCheck = 0;

String topic(const char* name)
{
  return String(MQTT_TOPIC) + "/" + name;
}

void mqttHandle()
{
  if (!remoteOn || strlen(MQTT_HOST) == 0 || WiFi.status() != WL_CONNECTED) return;

  if (!mqtt.connected())
  {
    if (millis() - lastMqttTry < 5000) return;
    lastMqttTry = millis();

    String id = "room-control-" + String((uint32_t)ESP.getEfuseMac(), HEX);
    // "offline" is published for us if the board drops off
    if (mqtt.connect(id.c_str(), MQTT_USER, MQTT_PASSWORD, topic("status").c_str(), 1, true, "offline"))
    {
      Serial.println("MQTT connected");
      mqtt.publish(topic("status").c_str(), "online", true);
      mqtt.subscribe(topic("cmd").c_str());
      lastState = "";  // send the state and log again
      logChanged = true;
    }
    else
    {
      Serial.printf("MQTT failed, rc=%d\n", mqtt.state());
    }
    return;
  }

  mqtt.loop();
  publishState();
  publishLog();
}

// Used inside the lockdown countdown: never reconnects, so the count doesn't stall
void serviceNetwork()
{
  server.handleClient();
  if (mqtt.connected())
  {
    mqtt.loop();
    publishState();
    publishLog();
  }
}

String stateJson()
{
  JsonDocument doc;
  doc["light"] = lightOn;
  doc["active"] = lockdownActive;
  doc["count"] = lockdownCount;
  doc["result"] = lockdownResult;
  doc["inRoom"] = inRoom;
  doc["tz"] = tzOffsetMin;
  doc["dst"] = dstOn;

  struct tm t;
  if (timeSynced && getLocalTime(&t, 0))
  {
    doc["h"] = t.tm_hour;
    doc["m"] = t.tm_min;
    doc["day"] = t.tm_wday;
  }

  JsonArray list = doc["routines"].to<JsonArray>();
  for (int i = 0; i < routineCount; i++)
  {
    JsonObject r = list.add<JsonObject>();
    r["h"] = routines[i].hour;
    r["m"] = routines[i].minute;
    r["days"] = routines[i].days;
    r["on"] = routines[i].action;
    r["en"] = routines[i].enabled;
  }

  String out;
  serializeJson(doc, out);
  return out;
}

// Publishes the state (retained) whenever it changes
void publishState()
{
  if (millis() - lastStateCheck < 200) return;
  lastStateCheck = millis();

  String s = stateJson();
  if (s == lastState) return;
  if (mqtt.publish(topic("state").c_str(), s.c_str(), true)) lastState = s;
}

// Publishes the activity log (retained) whenever something new is added
void publishLog()
{
  if (!logChanged) return;
  if (mqtt.publish(topic("log").c_str(), logJson().c_str(), true)) logChanged = false;
}

bool readRoutineJson(JsonDocument &doc, Routine &r)
{
  int h = doc["h"] | -1;
  int m = doc["m"] | -1;
  if (h < 0 || h > 23 || m < 0 || m > 59) return false;

  r.hour = h;
  r.minute = m;
  r.days = (doc["days"] | 0) & 0x7F;
  if (r.days == 0) r.days = 0x7F;  // no days = every day
  r.action = (doc["on"] | 0) ? 1 : 0;
  r.enabled = 1;
  return true;
}

// Commands from the dashboard, like {"cmd":"lightToggle"}
void onMessage(char* t, byte* payload, unsigned int len)
{
  JsonDocument doc;
  if (deserializeJson(doc, payload, len)) return;

  String cmd = doc["cmd"] | "";
  int i = doc["i"] | -1;
  Routine r;

  if (cmd == "lightToggle")
  {
    toggleLight();
    addLog(lightOn ? "Lights on (remote)" : "Lights off (remote)");
  }
  else if (cmd == "acToggle")
  {
    toggleAC();
    addLog("AC toggled (remote)");
  }
  else if (cmd == "lockdown")
  {
    if (!lockdownActive && inRoom)
    {
      remoteLockdown = true;
      lockdownBy = "remote";
    }
  }
  else if (cmd == "cancelLockdown")
  {
    if (lockdownActive)
    {
      cancelLockdownReq = true;
      cancelBy = "remote";
    }
  }
  else if (cmd == "deactivateLockdown") deactivateLockdown("remote");
  else if (cmd == "addRoutine")
  {
    if (routineCount < MAX_ROUTINES && readRoutineJson(doc, r))
    {
      insertRoutineSorted(r);
      saveRoutines();
    }
  }
  else if (cmd == "updateRoutine")
  {
    if (i >= 0 && i < routineCount && readRoutineJson(doc, r))
    {
      r.enabled = routines[i].enabled;
      removeRoutineAt(i);
      insertRoutineSorted(r);
      saveRoutines();
    }
  }
  else if (cmd == "deleteRoutine")
  {
    if (i >= 0 && i < routineCount)
    {
      removeRoutineAt(i);
      saveRoutines();
    }
  }
  else if (cmd == "toggleRoutine")
  {
    if (i >= 0 && i < routineCount)
    {
      routines[i].enabled = !routines[i].enabled;
      saveRoutines();
    }
  }
  else if (cmd == "setTime")
  {
    int tz = doc["tz"] | 9999;
    for (int k = 0; k < TZ_COUNT; k++)
    {
      if (tzOffsets[k] == tz)
      {
        tzOffsetMin = tz;
        dstOn = doc["dst"] | false;
        saveTimeConfig();
        applyTimeConfig();
        break;
      }
    }
  }
}

// Switches between remote mode (MQTT on) and local mode (board's page only)
void setRemote(bool on)
{
  if (on == remoteOn) return;
  remoteOn = on;
  prefs.begin("mode", false);
  prefs.putBool("remote", remoteOn);
  prefs.end();

  if (remoteOn)
  {
    lastMqttTry = 0;  // connect on the next loop
  }
  else if (mqtt.connected())
  {
    // tell the dashboard it's off on purpose, not dropped
    mqtt.publish(topic("status").c_str(), "local", true);
    mqtt.disconnect();
  }
  addLog(remoteOn ? "Remote access on (web)" : "Remote access off (web)");
}

void handleToggleRemote()
{
  setRemote(!remoteOn);
  server.sendHeader("Location", "/");
  server.send(303);
}

// ---------------- Local dashboard password ----------------
bool checkAuth()
{
  if (strlen(UI_PASSWORD) == 0) return true;
  if (server.authenticate("admin", UI_PASSWORD)) return true;
  server.requestAuthentication();
  return false;
}

void wifiConnect()
{
  if (strlen(WIFI_EAP_USER) > 0)
  {
    WiFi.begin(ssid, WPA2_AUTH_PEAP, WIFI_EAP_USER, WIFI_EAP_USER, password);
  }
  else
  {
    WiFi.begin(ssid, password);
  }
}

String webpage()
{
  String html = pageHeader("Room Control", false);

  // Header: title, time, WiFi dot
  html += "<div class='hero'><div><div class='hi'>Room Control</div><div class='sub'>";
  struct tm t;
  if (timeSynced && getLocalTime(&t, 0))
  {
    html += dayNames[t.tm_wday];
    html += " &middot; ";
    html += fmt12(t.tm_hour, t.tm_min);
  }
  else
  {
    html += "Time not synced";
  }
  html += "</div></div><span class='dot";
  html += (WiFi.status() == WL_CONNECTED) ? " ok" : "";
  html += "'></span></div>";

  // Lockdown banner while a countdown is running
  if (lockdownActive)
  {
    html += "<a href='/lockdown' class='card banner'><span>Lockdown in progress</span><span>View &rsaquo;</span></a>";
  }
  else if (lockdownResult == 1 && !inRoom)
  {
    html += "<a href='/lockdown' class='card banner'><span>Room locked</span><span>View &rsaquo;</span></a>";
  }

  // Next routine due to run
  html += "<a href='/routines' class='card'><h3>Up next</h3>";
  int nextIdx = -1;
  int nextDayOff = 0;
  if (findNextRoutine(nextIdx, nextDayOff))
  {
    Routine &nr = routines[nextIdx];
    html += "<div class='rt'><span class='tm'>";
    html += fmt12(nr.hour, nr.minute);
    html += "</span><span class='tag ";
    html += nr.action ? "tOn'>Lights ON" : "tOff'>Lights OFF";
    html += "</span></div><div class='sub'>";
    if (nextDayOff == 0) html += "Today";
    else if (nextDayOff == 1) html += "Tomorrow";
    else
    {
      struct tm nt;
      getLocalTime(&nt, 0);
      html += dayNames[(nt.tm_wday + nextDayOff) % 7];
    }
    html += "</div>";
  }
  else if (!timeSynced)
  {
    html += "<div class='sub'>Waiting for time sync</div>";
  }
  else
  {
    html += "<div class='sub'>No upcoming routines</div>";
  }
  html += "</a>";

  // Lights tile with a switch
  html += "<form action='/lightToggle' method='POST'><button type='submit' class='tile";
  html += lightOn ? " lit" : "";
  html += "'><div><div class='tl'>Lights</div><div class='ts'>";
  html += lightOn ? "On" : "Off";
  html += "</div></div><span class='sw";
  html += lightOn ? " on" : "";
  html += "'><i></i></span></button></form>";

  // AC tile
  html += "<form action='/acToggle' method='POST'><button type='submit' class='tile'>";
  html += "<div><div class='tl'>Air conditioner</div><div class='ts'>Tap to toggle</div></div>";
  html += "<span class='pill'>Toggle</span></button></form>";

  // Remote access tile (remote mode = MQTT on, local mode = this page only)
  html += "<form action='/toggleRemote' method='POST'><button type='submit' class='tile";
  html += remoteOn ? " lit" : "";
  html += "'><div><div class='tl'>Remote access</div><div class='ts'>";
  if (!remoteOn) html += "Off, local only";
  else if (mqtt.connected()) html += "On, connected";
  else html += "On, connecting...";
  html += "</div></div><span class='sw";
  html += remoteOn ? " on" : "";
  html += "'><i></i></span></button></form>";

  // Navigation tiles
  int activeCount = 0;
  for (int i = 0; i < routineCount; i++)
  {
    if (routines[i].enabled) activeCount++;
  }
  html += "<div class='grid'>";
  html += "<a href='/routines' class='tile'><div class='tl'>Routines</div><div class='ts'>";
  html += String(activeCount) + " active";
  html += "</div></a>";
  html += "<a href='/time' class='tile'><div class='tl'>Time</div><div class='ts'>";
  html += tzLabel(tzOffsetMin + (dstOn ? 60 : 0));
  html += "</div></a>";
  html += "</div>";

  // Small lockdown button, tucked in the corner (asks for confirmation first)
  html += "<div class='foot' style='justify-content:space-between'><a href='/log'><button type='button' class='ghost'>Activity</button></a>";
  html += "<form action='/lockdown' method='POST' onsubmit=\"return confirm('Start lockdown?')\">";
  html += "<button type='submit' class='ghost'>Lockdown</button>";
  html += "</form></div>";

  html += "</body></html>";
  return html;
}

void handleRoot()
{
  server.send(200, "text/html", webpage());
}

void handleLightToggle()
{
  toggleLight();
  addLog(lightOn ? "Lights on (web)" : "Lights off (web)");
  server.sendHeader("Location", "/");
  server.send(303);
}

void handleLightOn()
{
  turnOnLight();
  addLog("Lights on (web)");
  server.sendHeader("Location", "/");
  server.send(303);
}

void handleLightOff()
{
  turnOffLight();
  addLog("Lights off (web)");
  server.sendHeader("Location", "/");
  server.send(303);
}

void handleACToggle()
{
  toggleAC();
  addLog("AC toggled (web)");
  server.sendHeader("Location", "/");
  server.send(303);
}

bool wasConnected = false;

void WIFIHandle()
{
  bool connected = (WiFi.status() == WL_CONNECTED);
  if (connected && !wasConnected)  // just connected
  {
    wasConnected = true;
    digitalWrite(RLED, 0);
    for (int i = 0; i < 2; i++)
    {
      digitalWrite(GLED, 1);
      delay(100);
      digitalWrite(GLED, 0);
      delay(100);
    }

    applyTimeConfig();

    // Wait up to 2 seconds for NTP response
    struct tm timeinfo;
    if (getLocalTime(&timeinfo, 2000))
    {
      timeSynced = true;
      Serial.printf("Time synced: %02d:%02d\n", timeinfo.tm_hour, timeinfo.tm_min);
    }
  }

  // NTP can answer later than the 2s wait above, so keep checking (non-blocking)
  if (connected && !timeSynced)
  {
    struct tm timeinfo;
    if (getLocalTime(&timeinfo, 0)) timeSynced = true;
  }

  if (!connected && wasConnected)  // just disconnected
  {
    wasConnected = false;
    for (int i = 0; i < 2; i++)
    {
      digitalWrite(RLED, 1);
      delay(100);
      digitalWrite(RLED, 0);
      delay(100);
    }
    wifiConnect();  // attempt reconnect
  }
}

// Starts lockdown from the phone. systemOn() picks up the flag and runs the countdown.
void handleLockdownStart()
{
  // Only start a new one if nothing's running and the room isn't already locked.
  // Otherwise this just opens the lockdown page, which shows "Lockdown active".
  if (!lockdownActive && inRoom)
  {
    remoteLockdown = true;
    lockdownBy = "web";
  }
  server.sendHeader("Location", "/lockdown");
  server.send(303);
}

void handleCancelLockdown()
{
  if (lockdownActive)
  {
    cancelLockdownReq = true;
    cancelBy = "web";
  }
  server.sendHeader("Location", "/lockdown");
  server.send(303);
}

// Ends an active lockdown (room locked, waiting for motion) from the phone
void handleDeactivateLockdown()
{
  deactivateLockdown("web");
  server.sendHeader("Location", "/lockdown");
  server.send(303);
}

// Ends a lockdown once the room is locked (from the web page or the button)
void deactivateLockdown(const char* by)
{
  if (!lockdownActive && !inRoom)
  {
    inRoom = 1;
    turnOnLight();
    lockdownResult = 3;
    addLog("Lockdown deactivated (%s)", by);
  }
}

// Live status for the lockdown page
void handleLockStatus()
{
  String j = "{\"active\":";
  j += lockdownActive ? "true" : "false";
  j += ",\"count\":" + String(lockdownCount);
  j += ",\"result\":" + String(lockdownResult);
  j += ",\"inRoom\":";
  j += inRoom ? "true" : "false";
  j += "}";
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", j);
}

// Countdown / status page. Polls /lockStatus to stay live.
void handleLockdownPage()
{
  // Line icons (same style as the rest of the UI), swapped in by the script below
  const char* svgOpen = "<svg viewBox='0 0 24 24' fill='none' stroke='currentColor' stroke-width='1.6' stroke-linecap='round' stroke-linejoin='round'>";

  String html = pageHeader("Lockdown", true);
  html += "<h2>Lockdown</h2>";
  html += "<div class='card center'>";
  html += "<div id='n' class='big'></div>";
  html += "<div class='st' id='t'></div>";
  html += "<div class='sub' id='m'></div>";
  html += "<form method='POST' action='/cancelLockdown' id='cf' style='display:none'><button class='del full'>Cancel lockdown</button></form>";
  html += "<form method='POST' action='/deactivateLockdown' id='db' style='display:none'><button class='del full'>Deactivate lockdown</button></form>";
  html += "<a href='/' id='hb' style='display:none'><button class='save full'>Return to home</button></a>";
  html += "</div>";

  // Hidden icon templates
  html += "<div id='ic' style='display:none'>";
  html += "<span data-k='lock'>";
  html += svgOpen;
  html += "<rect x='4' y='11' width='16' height='10' rx='2.5'/><path d='M8 11V7.5a4 4 0 0 1 8 0V11'/><path d='M12 15.5v1.5'/></svg></span>";
  html += "<span data-k='unlock'>";
  html += svgOpen;
  html += "<rect x='4' y='11' width='16' height='10' rx='2.5'/><path d='M8 11V7.5a4 4 0 0 1 7.7-1.5'/><path d='M12 15.5v1.5'/></svg></span>";
  html += "<span data-k='bulb'>";
  html += svgOpen;
  html += "<path d='M9 18h6'/><path d='M10 21h4'/><path d='M12 3a6 6 0 0 0-3.6 10.8c.6.5 1 1.2 1.1 2V16h5v-.2c.1-.8.5-1.5 1.1-2A6 6 0 0 0 12 3z'/></svg></span>";
  html += "<span data-k='x'>";
  html += svgOpen;
  html += "<circle cx='12' cy='12' r='9'/><path d='M9 9l6 6M15 9l-6 6'/></svg></span>";
  html += "<span data-k='idle'>";
  html += svgOpen;
  html += "<circle cx='12' cy='12' r='9'/><path d='M8 12h8'/></svg></span>";
  html += "</div>";

  html += "<script>";
  html += "var n=document.getElementById('n'),t=document.getElementById('t'),m=document.getElementById('m'),";
  html += "cf=document.getElementById('cf'),hb=document.getElementById('hb'),db=document.getElementById('db');";
  html += "function icon(k,c){n.className='ico '+c;n.innerHTML=document.querySelector('#ic [data-k='+k+']').innerHTML;}";
  html += "function u(){fetch('/lockStatus').then(function(r){return r.json()}).then(function(s){";
  html += "if(s.active){n.className='big';n.textContent=s.count;t.textContent='Leave the room';";
  html += "m.textContent='Motion on 5 or 0 restarts the count.';cf.style.display='block';hb.style.display='none';db.style.display='none';return;}";
  html += "cf.style.display='none';hb.style.display='block';db.style.display=(s.result==1&&!s.inRoom)?'block':'none';";
  // result 1 = countdown finished: the room stays locked until someone walks back in
  html += "if(s.result==1&&!s.inRoom){icon('lock','iAc');t.textContent='Lockdown active';m.textContent='Walk in or press the button to unlock.';}";
  html += "else if(s.result==1){icon('bulb','iOk');t.textContent='Welcome back';m.textContent='Someone came back in, lights are on.';}";
  html += "else if(s.result==3){icon('unlock','iOk2');t.textContent='Lockdown deactivated';m.textContent='Lights are back on.';}";
  html += "else if(s.result==2){icon('x','iBad');t.textContent='Lockdown cancelled';m.textContent='Lights are back on.';}";
  html += "else{icon('idle','iMu');t.textContent='No lockdown';m.textContent='Start one from the home page.';}";
  html += "}).catch(function(){});}";
  html += "u();setInterval(u,500);";
  html += "</script>";

  html += "</body></html>";
  server.send(200, "text/html", html);
}

// Activity log page, refreshes itself every 2 seconds
void handleLogPage()
{
  String html = pageHeader("Activity", true);
  html += "<h2>Activity</h2><div class='card' id='l'><p class='muted'>Loading...</p></div>";
  html += "<p class='muted' style='font-size:12px'>Last 40 events. Cleared when the board restarts.</p>";
  html += "<script>function u(){fetch('/logData').then(function(r){return r.json()}).then(function(a){var h='';";
  html += "a.forEach(function(e){h+=\"<div class='lg'><div class='sub'>\"+e.t+\"</div><div>\"+e.m+\"</div></div>\";});";
  html += "document.getElementById('l').innerHTML=h||\"<p class='muted'>Nothing yet.</p>\";}).catch(function(){});}";
  html += "u();setInterval(u,2000);</script>";
  html += "</body></html>";
  server.send(200, "text/html", html);
}

void handleLogData()
{
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", logJson());
}

// ======================= Shared page bits =======================

// Common <head> + theme for every page
String pageHeader(const char* title, bool backLink)
{
  String html = "<!DOCTYPE html><html><head><meta charset='utf-8'>";
  html += "<meta name='viewport' content='width=device-width, initial-scale=1'>";
  html += "<title>";
  html += title;
  html += "</title><style>";
  html += ":root{color-scheme:dark;--bg:#07080b;--card:#1c2029;--line:#363c4a;--tx:#ffffff;--mu:#b0b7c3;--ac:#9b6dff;--ok:#22c55e;--bad:#ef4444}";
  html += "*{box-sizing:border-box;-webkit-tap-highlight-color:transparent}";
  html += "body{margin:0 auto;max-width:480px;padding:20px 16px 40px;background:var(--bg);color:var(--tx);font-family:-apple-system,BlinkMacSystemFont,'Segoe UI',Roboto,Helvetica,Arial,sans-serif}";
  html += "a{color:inherit;text-decoration:none}";
  html += "h2{font-size:28px;margin:4px 0 16px;font-weight:700;letter-spacing:-.02em}";
  html += "h3{margin:0 0 12px;color:var(--mu);font-weight:600;text-transform:uppercase;letter-spacing:.08em;font-size:12px}";
  html += ".back{display:inline-block;color:var(--mu);font-size:15px;margin-bottom:6px}";
  html += ".card{display:block;background:var(--card);border:1px solid var(--line);border-radius:18px;padding:16px;margin:12px 0}";
  html += "button{font:inherit;font-weight:600;font-size:15px;padding:12px 14px;border:0;border-radius:12px;color:var(--tx);background:#313745;cursor:pointer;transition:transform .08s}";
  html += "button:active{transform:scale(.97)}";
  html += ".go,.save{background:var(--ac);color:#fff}";
  html += ".del{background:rgba(239,68,68,.22);color:#ff8a8a}";
  html += ".full{width:100%;margin-top:14px}";
  html += "select,input[type=time]{width:100%;font:inherit;font-size:16px;padding:12px;border:1px solid var(--line);border-radius:12px;background:var(--bg);color:var(--tx)}";
  html += ".row{display:flex;gap:8px}.row>*{flex:1;min-width:0}";
  html += ".lbl{font-size:12px;color:var(--mu);margin:14px 0 6px;font-weight:600}";
  html += ".muted{text-align:center;color:var(--mu)}.center{text-align:center}";
  html += ".dim{opacity:.4}";
  html += ".editing{border-color:var(--ac);box-shadow:0 0 0 1px var(--ac)}";
  // Day picker: 7 equal columns so they always fit on one line
  html += ".days{display:grid;grid-template-columns:repeat(7,1fr);gap:5px}";
  html += ".days input{display:none}";
  html += ".days span{display:block;text-align:center;padding:10px 0;border-radius:10px;background:var(--bg);border:1px solid var(--line);color:var(--mu);font-size:12px;font-weight:600;user-select:none;cursor:pointer}";
  html += ".days input:checked+span{background:var(--ac);border-color:var(--ac);color:#fff}";
  // Routine cards
  html += ".rt{display:flex;justify-content:space-between;align-items:center}";
  html += ".tm{font-size:28px;font-weight:700;letter-spacing:-.02em}";
  html += ".tag{font-size:12px;font-weight:600;padding:4px 10px;border-radius:999px}";
  html += ".tOn{background:rgba(34,197,94,.22);color:#5cf08f}.tOff{background:rgba(239,68,68,.22);color:#ff8a8a}";
  html += ".mini{display:grid;grid-template-columns:repeat(7,1fr);gap:4px;margin-top:12px}";
  html += ".mini span{font-size:11px;text-align:center;padding:4px 0;border-radius:6px;color:#6b7383;background:var(--bg)}";
  html += ".mini span.a{color:#e0d4ff;background:rgba(155,109,255,.35);font-weight:700}";
  html += ".acts{display:flex;gap:8px;margin-top:14px}.acts>*{flex:1}.acts button{width:100%;margin:0}";
  // Home page
  html += ".hero{display:flex;justify-content:space-between;align-items:center;margin:8px 0 18px}";
  html += ".hi{font-size:30px;font-weight:700;letter-spacing:-.02em}";
  html += ".sub{color:var(--mu);font-size:14px;margin-top:3px}";
  html += ".dot{width:10px;height:10px;border-radius:50%;background:var(--bad)}.dot.ok{background:var(--ok);box-shadow:0 0 10px var(--ok)}";
  html += ".tile{width:100%;display:flex;justify-content:space-between;align-items:center;text-align:left;background:var(--card);border:1px solid var(--line);border-radius:18px;padding:20px;margin:0 0 12px}";
  html += ".tl{font-size:18px;font-weight:700}.ts{font-size:13px;color:var(--mu);margin-top:3px;font-weight:500}";
  html += ".tile.lit{background:linear-gradient(135deg,#4a2f94,#1f1a33);border-color:#7c5ce0}";
  html += ".sw{width:52px;height:30px;border-radius:999px;background:#454c5c;position:relative;flex:none;transition:background .2s}";
  html += ".sw i{position:absolute;top:3px;left:3px;width:24px;height:24px;border-radius:50%;background:#fff;transition:left .2s}";
  html += ".sw.on{background:var(--ac)}.sw.on i{left:25px}";
  html += ".pill{font-size:13px;font-weight:600;padding:7px 14px;border-radius:999px;background:#313745}";
  html += ".grid{display:grid;grid-template-columns:1fr 1fr;gap:12px}.grid .tile{display:block;margin:0}";
  html += ".foot{display:flex;justify-content:flex-end;margin-top:28px}";
  html += ".ghost{background:none;border:1px solid var(--line);color:var(--mu);font-size:12px;padding:7px 12px;font-weight:500}";
  html += ".banner{display:flex;justify-content:space-between;align-items:center;border-color:#b91c1c;background:rgba(239,68,68,.18);color:#ffb4b4;font-weight:600}";
  // Lockdown page
  html += ".big{font-size:96px;font-weight:800;letter-spacing:-.04em;margin:6px 0;font-variant-numeric:tabular-nums}";
  html += ".ico{width:84px;height:84px;margin:18px auto 14px;padding:18px;border-radius:50%}.ico svg{width:100%;height:100%;display:block}";
  html += ".iAc{color:var(--ac);background:rgba(155,109,255,.16)}.iOk{color:#facc15;background:rgba(250,204,21,.14)}";
  html += ".iBad{color:#ff8a8a;background:rgba(239,68,68,.16)}.iOk2{color:#5cf08f;background:rgba(34,197,94,.16)}.iMu{color:var(--mu);background:#262b36}";
  html += ".st{font-size:26px;font-weight:700;letter-spacing:-.02em;margin:4px 0 6px}";
  // Activity log
  html += ".lg{padding:10px 0;border-top:1px solid var(--line)}.lg:first-child{border-top:0;padding-top:0}.lg:last-child{padding-bottom:0}";
  html += ".lg .sub{margin:0 0 3px;font-size:12px;font-variant-numeric:tabular-nums}";
  // Checkbox shown as a switch
  html += ".tog{display:flex;justify-content:space-between;align-items:center;cursor:pointer;margin-top:18px}";
  html += ".tog input{display:none}.tog input:checked+.sw{background:var(--ac)}.tog input:checked+.sw i{left:25px}";
  html += "</style></head><body>";
  if (backLink) html += "<a href='/' class='back'>&lsaquo; Home</a>";
  return html;
}

// 24h -> "7:05 AM"
String fmt12(int h, int m)
{
  String p = h >= 12 ? "PM" : "AM";
  int h12 = h % 12;
  if (h12 == 0) h12 = 12;
  return String(h12) + ":" + (m < 10 ? "0" : "") + String(m) + " " + p;
}

// Finds the next enabled routine after the current minute (looks up to a week ahead).
// Returns false if there isn't one or the time isn't synced.
bool findNextRoutine(int &idx, int &dayOff)
{
  if (!timeSynced) return false;
  struct tm t;
  if (!getLocalTime(&t, 0)) return false;

  int nowMin = t.tm_hour * 60 + t.tm_min;
  long best = -1;
  for (int off = 0; off <= 7; off++)
  {
    int wday = (t.tm_wday + off) % 7;
    for (int i = 0; i < routineCount; i++)
    {
      Routine &r = routines[i];
      if (!r.enabled || !(r.days & (1 << wday))) continue;
      int rMin = r.hour * 60 + r.minute;
      if (off == 0 && rMin <= nowMin) continue;  // already passed today
      long when = off * 1440L + rMin;
      if (best < 0 || when < best)
      {
        best = when;
        idx = i;
        dayOff = off;
      }
    }
    if (best >= 0) break;  // earliest day with a routine found
  }
  return best >= 0;
}

// minutes -> "UTC+05:30"
String tzLabel(int mins)
{
  char buf[12];
  int a = abs(mins);
  snprintf(buf, sizeof(buf), "UTC%c%02d:%02d", mins < 0 ? '-' : '+', a / 60, a % 60);
  return String(buf);
}

// ======================= Routines =======================

void loadRoutines()
{
  prefs.begin("routines", true);
  routineCount = prefs.getInt("count", 0);
  if (routineCount < 0 || routineCount > MAX_ROUTINES) routineCount = 0;
  if (routineCount > 0) prefs.getBytes("list", routines, sizeof(Routine) * routineCount);
  prefs.end();
}

void saveRoutines()
{
  prefs.begin("routines", false);
  prefs.putInt("count", routineCount);
  if (routineCount > 0) prefs.putBytes("list", routines, sizeof(Routine) * routineCount);
  else prefs.remove("list");
  prefs.end();
}

// Runs each routine once when its minute arrives
void checkRoutines()
{
  if (!timeSynced) return;

  struct tm t;
  if (!getLocalTime(&t, 0)) return;

  int nowMin = t.tm_hour * 60 + t.tm_min;
  if (nowMin == lastRoutineMinute) return;  // already handled this minute
  lastRoutineMinute = nowMin;

  for (int i = 0; i < routineCount; i++)
  {
    Routine &r = routines[i];
    if (!r.enabled) continue;
    if (!(r.days & (1 << t.tm_wday))) continue;
    if (r.hour * 60 + r.minute != nowMin) continue;

    if (r.action) turnOnLight();
    else turnOffLight();
    addLog(r.action ? "Routine: lights on" : "Routine: lights off");
  }
}

void redirectToRoutines()
{
  server.sendHeader("Location", "/routines");
  server.send(303);
}

void handleRoutinesPage()
{
  String html = pageHeader("Routines", true);
  html += "<h2>Routines</h2>";

  // Are we editing one? (/routines?edit=N)
  int editIdx = -1;
  if (server.hasArg("edit"))
  {
    int e = server.arg("edit").toInt();
    if (e >= 0 && e < routineCount) editIdx = e;
  }
  bool editing = editIdx >= 0;

  // Values to prefill the form with (defaults for a new routine)
  int fHour = 7, fMinute = 0, fAction = 1;
  uint8_t fDays = 0x7F;
  if (editing)
  {
    fHour = routines[editIdx].hour;
    fMinute = routines[editIdx].minute;
    fAction = routines[editIdx].action;
    fDays = routines[editIdx].days;
  }

  // ---- Add / edit form, always on top ----
  html += "<div class='card";
  html += editing ? " editing" : "";
  html += "'><h3>";
  html += editing ? "Edit routine" : "Add routine";
  html += "</h3>";

  if (editing || routineCount < MAX_ROUTINES)
  {
    html += "<form method='POST' action='";
    html += editing ? "/updateRoutine" : "/addRoutine";
    html += "'>";
    if (editing) html += "<input type='hidden' name='i' value='" + String(editIdx) + "'>";

    char timeVal[6];
    snprintf(timeVal, sizeof(timeVal), "%02d:%02d", fHour, fMinute);

    html += "<div class='row'>";
    html += "<input type='time' name='time' required value='";
    html += timeVal;
    html += "'>";
    html += "<select name='action'>";
    html += fAction ? "<option value='1' selected>Lights on</option><option value='0'>Lights off</option>"
                    : "<option value='1'>Lights on</option><option value='0' selected>Lights off</option>";
    html += "</select></div>";

    html += "<div class='lbl'>Days</div><div class='days'>";
    for (int d = 0; d < 7; d++)
    {
      html += "<label><input type='checkbox' name='d" + String(d) + "'";
      if (fDays & (1 << d)) html += " checked";
      html += "><span>";
      html += dayNames[d];
      html += "</span></label>";
    }
    html += "</div>";

    if (editing)
    {
      html += "<div class='acts'>";
      html += "<a href='/routines' style='flex:1'><button type='button' class='full' style='margin:0'>Cancel</button></a>";
      html += "<button class='save' style='flex:1'>Save changes</button>";
      html += "</div></form>";
    }
    else
    {
      html += "<button class='go full'>Add routine</button></form>";
    }
  }
  else
  {
    html += "<p class='muted'>Max routines reached (" + String(MAX_ROUTINES) + "). Delete one to add more.</p>";
  }
  html += "</div>";

  // ---- Existing routines, sorted by time ----
  if (routineCount == 0) html += "<p class='muted'>No routines yet.</p>";

  for (int i = 0; i < routineCount; i++)
  {
    Routine &r = routines[i];
    html += "<div class='card";
    html += r.enabled ? "" : " dim";
    html += (i == editIdx) ? " editing" : "";
    html += "'><div class='rt'><span class='tm'>";
    html += fmt12(r.hour, r.minute);
    html += "</span><span class='tag ";
    html += r.action ? "tOn'>Lights ON" : "tOff'>Lights OFF";
    html += "</span></div>";

    // Active days highlighted
    html += "<div class='mini'>";
    for (int d = 0; d < 7; d++)
    {
      html += (r.days & (1 << d)) ? "<span class='a'>" : "<span>";
      html += dayNames[d];
      html += "</span>";
    }
    html += "</div>";

    String idx = String(i);
    html += "<div class='acts'>";
    html += "<form method='GET' action='/routines'><input type='hidden' name='edit' value='" + idx + "'><button class='save'>Edit</button></form>";
    html += "<form method='POST' action='/toggleRoutine'><input type='hidden' name='i' value='" + idx + "'><button>";
    html += r.enabled ? "Disable" : "Enable";
    html += "</button></form>";
    html += "<form method='POST' action='/deleteRoutine' onsubmit=\"return confirm('Delete this routine?')\"><input type='hidden' name='i' value='" + idx + "'><button class='del'>Delete</button></form>";
    html += "</div></div>";
  }

  html += "</body></html>";
  server.send(200, "text/html", html);
}

// Reads time / action / days from the submitted form. Returns false if the time is invalid.
bool readRoutineForm(Routine &r)
{
  if (!server.hasArg("time")) return false;
  String t = server.arg("time");  // "HH:MM", 24h, from the time picker
  int colon = t.indexOf(':');
  if (colon <= 0) return false;

  int h = t.substring(0, colon).toInt();
  int m = t.substring(colon + 1).toInt();
  if (h < 0 || h > 23 || m < 0 || m > 59) return false;

  r.hour = h;
  r.minute = m;
  r.days = 0;
  for (int d = 0; d < 7; d++)
  {
    if (server.hasArg("d" + String(d))) r.days |= (1 << d);
  }
  if (r.days == 0) r.days = 0x7F;  // no days ticked = every day
  r.action = server.arg("action").toInt() ? 1 : 0;
  r.enabled = 1;
  return true;
}

// Inserts in time order so the list reads top to bottom through the day
void insertRoutineSorted(const Routine &r)
{
  int pos = routineCount;
  int key = r.hour * 60 + r.minute;
  while (pos > 0 && routines[pos - 1].hour * 60 + routines[pos - 1].minute > key)
  {
    routines[pos] = routines[pos - 1];
    pos--;
  }
  routines[pos] = r;
  routineCount++;
}

void removeRoutineAt(int i)
{
  for (int j = i; j < routineCount - 1; j++) routines[j] = routines[j + 1];
  routineCount--;
}

void handleAddRoutine()
{
  Routine r;
  if (routineCount < MAX_ROUTINES && readRoutineForm(r))
  {
    insertRoutineSorted(r);
    saveRoutines();
  }
  redirectToRoutines();
}

void handleUpdateRoutine()
{
  int i = server.arg("i").toInt();
  Routine r;
  if (server.hasArg("i") && i >= 0 && i < routineCount && readRoutineForm(r))
  {
    r.enabled = routines[i].enabled;  // editing keeps its enabled/disabled state
    removeRoutineAt(i);
    insertRoutineSorted(r);           // re-sort in case the time changed
    saveRoutines();
  }
  redirectToRoutines();
}

void handleDeleteRoutine()
{
  int i = server.arg("i").toInt();
  if (server.hasArg("i") && i >= 0 && i < routineCount)
  {
    removeRoutineAt(i);
    saveRoutines();
  }
  redirectToRoutines();
}

void handleToggleRoutine()
{
  int i = server.arg("i").toInt();
  if (server.hasArg("i") && i >= 0 && i < routineCount)
  {
    routines[i].enabled = !routines[i].enabled;
    saveRoutines();
  }
  redirectToRoutines();
}

// ======================= Time settings =======================

void loadTimeConfig()
{
  prefs.begin("timecfg", true);
  tzOffsetMin = prefs.getInt("tz", 120);  // default UTC+2 (Cairo)
  dstOn = prefs.getBool("dst", false);
  prefs.end();
}

void saveTimeConfig()
{
  prefs.begin("timecfg", false);
  prefs.putInt("tz", tzOffsetMin);
  prefs.putBool("dst", dstOn);
  prefs.end();
}

// Pushes the current timezone + DST into the ESP32's clock
void applyTimeConfig()
{
  configTime((long)tzOffsetMin * 60, dstOn ? 3600 : 0, ntpServer);
  lastRoutineMinute = -1;  // the local minute just changed meaning, re-evaluate
}

void handleTimePage()
{
  String html = pageHeader("Time Settings", true);
  html += "<h2>Time</h2>";

  // Current time readout
  struct tm t;
  html += "<div class='card'><h3>Now</h3>";
  if (timeSynced && getLocalTime(&t, 0))
  {
    html += "<div class='tm'>";
    html += fmt12(t.tm_hour, t.tm_min);
    html += "</div><div class='sub'>";
    html += dayNames[t.tm_wday];
    html += " &middot; ";
  }
  else
  {
    html += "<div class='tm'>--:--</div><div class='sub'>Not synced yet (needs WiFi) &middot; ";
  }
  html += tzLabel(tzOffsetMin + (dstOn ? 60 : 0));
  html += "</div></div>";

  // Settings form
  html += "<div class='card'><h3>Settings</h3><form method='POST' action='/setTime'>";
  html += "<div class='lbl' style='margin-top:0'>Timezone</div><select name='tz'>";
  for (int i = 0; i < TZ_COUNT; i++)
  {
    html += "<option value='" + String(tzOffsets[i]) + "'";
    if (tzOffsets[i] == tzOffsetMin) html += " selected";
    html += ">";
    html += tzLabel(tzOffsets[i]);
    if (tzOffsets[i] == 120) html += " (Cairo)";
    html += "</option>";
  }
  html += "</select>";
  html += "<label class='tog'><div><div class='tl' style='font-size:15px'>Daylight saving</div><div class='ts'>Adds 1 hour</div></div>";
  html += "<input type='checkbox' name='dst'";
  if (dstOn) html += " checked";
  html += "><span class='sw'><i></i></span></label>";
  html += "<button class='save full'>Save</button>";
  html += "</form></div>";

  html += "</body></html>";
  server.send(200, "text/html", html);
}

void handleSetTime()
{
  if (server.hasArg("tz"))
  {
    int tz = server.arg("tz").toInt();

    // Only accept offsets from the list
    for (int i = 0; i < TZ_COUNT; i++)
    {
      if (tzOffsets[i] == tz)
      {
        tzOffsetMin = tz;
        break;
      }
    }
    dstOn = server.hasArg("dst");  // unticked checkboxes aren't sent at all

    saveTimeConfig();
    applyTimeConfig();
  }
  server.sendHeader("Location", "/time");
  server.send(303);
}

void setup()
{
  pinMode(A, OUTPUT);
  pinMode(B, OUTPUT);
  pinMode(C, OUTPUT);
  pinMode(D, OUTPUT);
  pinMode(E, OUTPUT);
  pinMode(F, OUTPUT);
  pinMode(G, OUTPUT);
  pinMode(motionSensor, INPUT);
  pinMode(button, INPUT);

  pinMode(GLED, OUTPUT);
  pinMode(RLED, OUTPUT);

  digitalWrite(RLED, 1);

  Serial.begin(9600);

  // Load saved settings before WiFi, since connecting applies the time config
  loadTimeConfig();
  prefs.begin("mode", true);
  remoteOn = prefs.getBool("remote", true);
  prefs.end();
  loadRoutines();

  wifiConnect();
  WIFIHandle();

  // Routes
  server.on("/", []() { if (checkAuth()) handleRoot(); });
  server.on("/lightToggle", HTTP_POST, []() { if (checkAuth()) handleLightToggle(); });
  server.on("/acToggle", HTTP_POST, []() { if (checkAuth()) handleACToggle(); });
  server.on("/lightOn", HTTP_POST, []() { if (checkAuth()) handleLightOn(); });
  server.on("/lightOff", HTTP_POST, []() { if (checkAuth()) handleLightOff(); });
  server.on("/lockdown", HTTP_POST, []() { if (checkAuth()) handleLockdownStart(); });
  server.on("/lockdown", HTTP_GET, []() { if (checkAuth()) handleLockdownPage(); });
  server.on("/cancelLockdown", HTTP_POST, []() { if (checkAuth()) handleCancelLockdown(); });
  server.on("/deactivateLockdown", HTTP_POST, []() { if (checkAuth()) handleDeactivateLockdown(); });
  server.on("/lockStatus", HTTP_GET, []() { if (checkAuth()) handleLockStatus(); });

  server.on("/routines", HTTP_GET, []() { if (checkAuth()) handleRoutinesPage(); });
  server.on("/addRoutine", HTTP_POST, []() { if (checkAuth()) handleAddRoutine(); });
  server.on("/updateRoutine", HTTP_POST, []() { if (checkAuth()) handleUpdateRoutine(); });
  server.on("/deleteRoutine", HTTP_POST, []() { if (checkAuth()) handleDeleteRoutine(); });
  server.on("/toggleRoutine", HTTP_POST, []() { if (checkAuth()) handleToggleRoutine(); });

  server.on("/time", HTTP_GET, []() { if (checkAuth()) handleTimePage(); });
  server.on("/setTime", HTTP_POST, []() { if (checkAuth()) handleSetTime(); });
  server.on("/log", HTTP_GET, []() { if (checkAuth()) handleLogPage(); });
  server.on("/logData", HTTP_GET, []() { if (checkAuth()) handleLogData(); });
  server.on("/toggleRemote", HTTP_POST, []() { if (checkAuth()) handleToggleRemote(); });
  server.begin();

  net.setCACert(rootCA);
  mqtt.setServer(MQTT_HOST, 8883);
  mqtt.setCallback(onMessage);
  mqtt.setBufferSize(4096);  // big enough for the activity log

  acServo.attach(ACServoPin);
  lightServo.attach(lightServoPin);
  IrReceiver.begin(IRrecieverPin);

  inRoom = 1;
  lightOn = 0;
  acOn = 0;
  lightServo.write(110);
  acServo.write(110);
}

void loop()
{
  server.handleClient();
  WIFIHandle();
  mqttHandle();
#if MOTION_DEBUG
  motionDebug();
#endif
  watchMotion();
  systemOn();
  checkRoutines();
}

//System function
void systemOn()
{
  //If reciever detected
  if (IrReceiver.decode())
  {
    if (IrReceiver.decodedIRData.decodedRawData == 0xBA45FF00)
    {
      if (!lightOn)
      {
        turnOnLight();
      }
      else
      {
        turnOffLight();
      }
      addLog(lightOn ? "Lights on (IR remote)" : "Lights off (IR remote)");
    }
    else if (IrReceiver.decodedIRData.decodedRawData == 0xB847FF00)
    {
      toggleAC();
      addLog("AC toggled (IR remote)");
    }
    delay(100);
    IrReceiver.resume();
  }

  // Button while the room is locked ends the lockdown
  if (digitalRead(button) && !inRoom)
  {
    deactivateLockdown("button");

    // wait for release so it doesn't start a new lockdown
    while (digitalRead(button))
    {
      serviceNetwork();
      delay(10);
    }
    delay(50);
  }

  // Button pressed or lockdown requested from the web page
  if (digitalRead(button) || remoteLockdown)
  {
    if (!remoteLockdown) lockdownBy = "button";
    remoteLockdown = false;
    startLockdown();
  }

  // Motion sensing logic
  if (!inRoom && digitalRead(motionSensor))
  {
    inRoom = 1;
    turnOnLight();
    addLog("Motion: room unlocked, lights on");
  }
}

// Lockdown: mark not in room, turn off the lights and run a 9 second countdown.
// The button or the web page's Cancel aborts it. Motion on 5 or 0 restarts it.
// The web server keeps running during the countdown so the phone can watch and cancel.
void startLockdown()
{
  remoteLockdown = false;
  cancelLockdownReq = false;
  lockdownActive = true;
  lockdownResult = 0;

  inRoom = 0;
  turnOffLight();
  addLog("Lockdown started (%s)", lockdownBy);

  // Wait for the first press to be released so it isn't mistaken for the abort press
  while (digitalRead(button))
  {
    serviceNetwork();
    delay(10);
  }
  delay(50);  // debounce

  bool aborted = false;
  int countdown = 9;
  while (countdown >= 0 && !aborted)
  {
    lockdownCount = countdown;
    printNum(countdown);

    // Wait 1 second while watching the button and the web page (abort)
    unsigned long start = millis();
    while (millis() - start < 1000)
    {
      serviceNetwork();
      watchMotion();
      if (digitalRead(button) || cancelLockdownReq)
      {
        if (!cancelLockdownReq) cancelBy = "button";
        aborted = true;
        break;
      }
      delay(10);
    }
    if (aborted) break;

    // Every 5 seconds (on 5 and 0) check for motion. If someone's still moving, restart.
    if (countdown % 5 == 0 && digitalRead(motionSensor))
    {
      addLog("Motion at %d, countdown restarted", countdown);
      countdown = 9;
      continue;
    }
    countdown--;
  }

  printNum(-1);  // clear the 7 segment

  lockdownActive = false;
  lockdownCount = -1;
  lockdownResult = aborted ? 2 : 1;
  if (aborted) addLog("Lockdown cancelled (%s)", cancelBy);
  else addLog("Room locked");
  cancelLockdownReq = false;
  remoteLockdown = false;  // ignore any start request that came in during the countdown

  if (aborted)
  {
    inRoom = 1;
    turnOnLight();

    while (digitalRead(button))
    {
      serviceNetwork();
      delay(10);
    }
    delay(50);
  }
}

//Toggles room lights
void toggleLight()
{
  if (!lightOn)
  {
    turnOnLight();
  }
  else
  {
    turnOffLight();
  }
}

//Turns on room lights
void turnOnLight()
{
  lightServo.write(75);
  delay(200);
  lightServo.write(110);
  lightOn = 1;
}

//Turns off room lights
void turnOffLight()
{
  lightServo.write(145);
  delay(200);
  lightServo.write(110);
  lightOn = 0;
}

//Toggles AC
void pressACServo()
{
  acServo.write(75);
  delay(100);
  acServo.write(110);
}

void toggleAC()
{
  if (acPending && millis() - lastACPress < AC_DELAY_MS)
  {
    // Any toggle within 3.5s of the previous toggle is a single press
    pressACServo();
  }
  else
  {
    // Fresh toggle: double press
    pressACServo();
    delay(200);
    pressACServo();
    acPending = true;
  }
  lastACPress = millis();  // restarts the 3.5s window on every toggle
  acOn = !acOn;
}

//Prints number on 7 segment
void printNum(int num)
{
  switch (num)
  {
    case 0:
      digitalWrite(A, 1);
      digitalWrite(B, 1);
      digitalWrite(C, 1);
      digitalWrite(D, 1);
      digitalWrite(E, 1);
      digitalWrite(F, 1);
      digitalWrite(G, 0);
      break;
    case 1:
      digitalWrite(A, 0);
      digitalWrite(B, 1);
      digitalWrite(C, 1);
      digitalWrite(D, 0);
      digitalWrite(E, 0);
      digitalWrite(F, 0);
      digitalWrite(G, 0);
      break;
    case 2:
      digitalWrite(A, 1);
      digitalWrite(B, 1);
      digitalWrite(C, 0);
      digitalWrite(D, 1);
      digitalWrite(E, 1);
      digitalWrite(F, 0);
      digitalWrite(G, 1);
      break;
    case 3:
      digitalWrite(A, 1);
      digitalWrite(B, 1);
      digitalWrite(C, 1);
      digitalWrite(D, 1);
      digitalWrite(E, 0);
      digitalWrite(F, 0);
      digitalWrite(G, 1);
      break;
    case 4:
      digitalWrite(A, 0);
      digitalWrite(B, 1);
      digitalWrite(C, 1);
      digitalWrite(D, 0);
      digitalWrite(E, 0);
      digitalWrite(F, 1);
      digitalWrite(G, 1);
      break;
    case 5:
      digitalWrite(A, 1);
      digitalWrite(B, 0);
      digitalWrite(C, 1);
      digitalWrite(D, 1);
      digitalWrite(E, 0);
      digitalWrite(F, 1);
      digitalWrite(G, 1);
      break;
    case 6:
      digitalWrite(A, 1);
      digitalWrite(B, 0);
      digitalWrite(C, 1);
      digitalWrite(D, 1);
      digitalWrite(E, 1);
      digitalWrite(F, 1);
      digitalWrite(G, 1);
      break;
    case 7:
      digitalWrite(A, 1);
      digitalWrite(B, 1);
      digitalWrite(C, 1);
      digitalWrite(D, 0);
      digitalWrite(E, 0);
      digitalWrite(F, 0);
      digitalWrite(G, 0);
      break;
    case 8:
      digitalWrite(A, 1);
      digitalWrite(B, 1);
      digitalWrite(C, 1);
      digitalWrite(D, 1);
      digitalWrite(E, 1);
      digitalWrite(F, 1);
      digitalWrite(G, 1);
      break;
    case 9:
      digitalWrite(A, 1);
      digitalWrite(B, 1);
      digitalWrite(C, 1);
      digitalWrite(D, 1);
      digitalWrite(E, 0);
      digitalWrite(F, 1);
      digitalWrite(G, 1);
      break;
    default:
      digitalWrite(A, 0);
      digitalWrite(B, 0);
      digitalWrite(C, 0);
      digitalWrite(D, 0);
      digitalWrite(E, 0);
      digitalWrite(F, 0);
      digitalWrite(G, 0);
      break;
  }
}

// Call this function to get hex code of the remote button
void read()
{
  if (IrReceiver.decode())
  {
    Serial.print("Data: ");
    Serial.println(IrReceiver.decodedIRData.decodedRawData, HEX);
    delay(100);
    IrReceiver.resume();
  }
}



/*
Power       BA45FF00
Vol+        B946FF00
Func/Stop   B847FF00
Previous    BB44FF00
Play        BF40FF00
Next        BC43FF00
Down        F807FF00
Vol-        EA15FF00
Up          F609FF00
0           E916FF00
EQ          E619FF00
ST/REPT     F20DFF00
1           F30CFF00
2           E718FF00
3           A15EFF00
4           F708FF00
5           E31CFF00
6           A55AFF00
7           BD42FF00
8           AD52FF00
9           B54AFF00
*/
