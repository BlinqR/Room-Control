# mk1 Remote

> **Status: beta.** It hasn't been tested on real hardware yet. If you just want something that works, use [mk1 Local](../mk1-local).

Same features and hardware as [mk1 Local](../mk1-local), plus control from **anywhere with internet**, not just your home WiFi.

**Pick this one if** you want to control your room while you're away, or your network (for example a campus or dorm network) doesn't let you reach the board directly. If you only need control at home, mk1 Local is simpler.

## How it works

- The board connects out to a free MQTT broker ([EMQX Cloud Serverless](https://www.emqx.com/en/cloud/serverless-mqtt)) over TLS.
- The dashboard is hosted on GitHub Pages ([web/remote](../../web/remote)) and has the same look as the local one.
- When you tap a button, the dashboard sends the command through the broker to the board. The board publishes its state back the same way.
- Because the board connects out, you don't need port forwarding or a public IP.
- The board's own local dashboard still works on your WiFi, now behind a password.

## Setup

### 1. EMQX Cloud

1. Make a free account at [emqx.com/en/cloud](https://www.emqx.com/en/cloud) and open the console.
2. Create a **New Deployment**, choose **Serverless** and leave the **Spend Limit at $0**. This keeps it on the free monthly quota (1 million session minutes and 1 GB of traffic), which is far more than one board needs. If the quota ever runs out, the deployment pauses instead of charging you.
3. Open the deployment and copy its **Address** (like `xxxx.ala.eu-central-1.emqxsl.com`).
4. Go to **Access Control → Authentication → Add** and create a username and password. You'll use them on the board and on the dashboard.

### 2. Board

1. Install these libraries from the Library Manager:
   - **ESP32Servo**
   - **IRremote**
   - **PubSubClient** (by Nick O'Leary)
   - **ArduinoJson** (by Benoit Blanchon, version 7)
2. Open [Room_Control.ino](Room_Control.ino) and fill in the settings at the top:
   ```cpp
   #define WIFI_SSID     "your wifi"
   #define WIFI_PASSWORD "your wifi password"
   #define WIFI_EAP_USER ""   // only for campus logins, see below

   #define MQTT_HOST     "xxxx.ala.eu-central-1.emqxsl.com"
   #define MQTT_USER     "your EMQX username"
   #define MQTT_PASSWORD "your EMQX password"
   #define MQTT_TOPIC    "room-control"

   #define UI_PASSWORD   "password for the local dashboard"
   ```
3. Upload it and open the Serial Monitor at 9600 baud. You should see `MQTT connected`.

**Campus WiFi (WPA2-Enterprise):** if your network asks for your student username and password, put the network name in `WIFI_SSID`, your username in `WIFI_EAP_USER` and your password in `WIFI_PASSWORD`. It uses PEAP, which is what most universities (and eduroam) use. If your network uses a browser login page instead, the board can't sign in there. Ask IT whether there's a network for devices you can register it on.

### 3. Dashboard

1. In the repo, go to **Settings → Pages** and set **Source** to **GitHub Actions**.
2. Go to **Actions → Deploy remote dashboard → Run workflow** (it also runs on its own whenever `web/remote` changes).
3. Open `https://<your-username>.github.io/Room-Control/` and sign in with the broker address, username and password. Your browser remembers the login.

## Remote and local mode

The **Remote access** switch on the board's own page (open its IP address on your WiFi) turns MQTT on or off:

- **On (remote mode):** the board stays connected to EMQX, so the hosted dashboard works from anywhere.
- **Off (local mode):** the board disconnects from EMQX and only its own page works. The hosted dashboard shows "Remote access is off on the board".

The choice is saved in flash, so it survives restarts. It can only be turned back on from the local page, since the hosted dashboard can't reach the board while it's off.

## Local dashboard

Open the board's IP address on the same WiFi as before. The browser asks for a login: the username is `admin` and the password is `UI_PASSWORD`. Leave `UI_PASSWORD` empty to turn the password off.

## Security

- The hosted page is public, but it can't do anything until you sign in with your broker username and password.
- Never commit your filled-in sketch. Blank out the WiFi, MQTT and UI passwords before pushing.
- The connection to EMQX is encrypted. The local dashboard uses plain HTTP, so the password is only meant to keep other people on your network out.

## MQTT topics

| Topic | Direction | Contents |
|---|---|---|
| `room-control/cmd` | dashboard → board | JSON command, like `{"cmd":"lightToggle"}` |
| `room-control/state` | board → dashboard | JSON state (retained) |
| `room-control/status` | board → dashboard | `online` / `offline` (retained) |
| `room-control/log` | board → dashboard | Activity log, newest first (retained) |

Commands: `lightToggle`, `acToggle`, `lockdown`, `cancelLockdown`, `deactivateLockdown`, `addRoutine` (`h`, `m`, `days`, `on`), `updateRoutine` (same plus `i`), `deleteRoutine` (`i`), `toggleRoutine` (`i`), `setTime` (`tz`, `dst`).

If you change `MQTT_TOPIC`, change `TOPIC` at the top of [web/remote/app.js](../../web/remote/app.js) too.
