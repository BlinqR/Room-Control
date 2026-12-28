# Room Control

An ESP32-based smart room controller. It switches the room light and the AC using servos, and can be controlled from a web dashboard, an IR remote, a physical button, a motion sensor, or scheduled routines.

## Board versions

| Version | Status | Firmware | Hardware |
|---|---|---|---|
| mk1 | Current | [firmware/mk1-local](firmware/mk1-local) (local) · [firmware/mk1-remote](firmware/mk1-remote) (remote, beta) | [hardware/mk1](hardware/mk1) |
| mk2 | In development (adds a TFT display) | [firmware/mk2](firmware/mk2) | — |

## Local or Remote: which one do I want?

mk1 comes in two firmware versions. Both run on the same hardware and have the same features. The only difference is where you can control the room from.

| | **Local** (recommended) | **Remote** (beta) |
|---|---|---|
| Control from | Devices on the same WiFi as the board | Anywhere with internet |
| Setup | Set WiFi, upload, done | Also needs a free EMQX Cloud account and the hosted dashboard |
| Extra accounts | None | EMQX Cloud Serverless (free) |
| Dashboard | Served by the board | Hosted online (GitHub Pages), same look |
| Folder | [firmware/mk1-local](firmware/mk1-local) | [firmware/mk1-remote](firmware/mk1-remote) + [web/remote](web/remote) |

**Not sure? Use Local.** It's the simplest to set up and covers most rooms. Pick Remote only if you want to control the room while you're away, or your network doesn't let you reach the board directly.

Everything below describes mk1 Local. Remote setup lives in its own folder.

## Features

- **Web dashboard:** a dark, mobile-friendly interface for any device on your network. Toggle the light and the AC, see the next routine, and get to the Routines, Time and Lockdown pages.
- **Routines:** schedule as many as 10 light events. Each one has a time, the days of the week it runs, and whether it turns the light on or off. You can add, edit, enable/disable and delete routines from the web page. They're stored in flash and survive power loss.
- **Time settings page:** pick your timezone (including half-hour and 45-minute offsets) and turn daylight saving time on or off from the browser. Time comes from an NTP server, and the settings are saved in flash.
- **Lockdown (leave-room mode):** start it with the physical button or from the web dashboard. The light turns off and a 9-second countdown shows on the 7-segment display.
  - **Motion-aware countdown:** at 5 and at 0 the sensor is checked. If there's still motion (you haven't left yet, or the sensor is still holding from your last movement), the countdown restarts from 9. This stops the light turning back on straight after the countdown.
  - **Cancel or deactivate from anywhere:** press the button again during the countdown, or use the lockdown page on your phone. You can cancel during the countdown, and once the room is locked you can deactivate it from the page or by pressing the button.
  - **Live status page:** shows the countdown in real time, then the room's state: locked, someone came back in, cancelled or deactivated.
  - **Auto-unlock:** once the room is locked, motion turns the light back on (someone coming back in).
- **IR remote:** toggle the light and the AC with a remote control.
- **AC toggle handling:** the AC takes about 3.3 seconds to apply a toggle. Toggling again inside that window sends a single servo press instead of a double press, and every toggle restarts the window.
- **Activity log:** an Activity page (link at the bottom of the dashboard) lists the last 40 events with millisecond timestamps: lights, AC, lockdowns, routines, and who triggered each one (web, button, IR remote, routine or motion). While a lockdown is running or the room is locked, it also logs every motion pulse and how long it lasted, which helps track down false triggers. The log lives in RAM and clears when the board restarts.
- **Status LEDs:** the red LED is on while WiFi is disconnected. Both LEDs give short blink patterns when WiFi connects or drops.

## Hardware

- ESP32 development board
- 2 servos: one flips the light switch, one presses the AC button
- IR receiver and an IR remote
- Motion sensor (PIR)
- Push button
- 7-segment display (single digit)
- Green and red LEDs

### Schematic

- [Schematic (PDF)](hardware/mk1/schematic.pdf)

### Pin mapping

| Function | GPIO |
|---|---|
| Motion sensor | 35 |
| Light servo | 33 |
| AC servo | 32 |
| Button | 21 |
| IR receiver | 34 |
| 7-segment A / B / C / D / E / F / G | 5 / 17 / 16 / 0 / 4 / 18 / 19 |
| Green LED (GLED) | 2 |
| Red LED (RLED) | 15 |

## Software setup

1. Install the ESP32 board package in the Arduino IDE.
2. Install these libraries from the Library Manager:
   - **ESP32Servo**
   - **IRremote**
3. Open `firmware/mk1-local/Room_Control.ino` and set your WiFi credentials at the top of the file:
   ```cpp
   #define WIFI_SSID     "YOUR_WIFI_SSID"
   #define WIFI_PASSWORD "YOUR_WIFI_PASSWORD"
   ```
4. Upload the sketch and open the Serial Monitor at 9600 baud. Once the board connects to WiFi, open its IP address in a browser.
5. Go to **Time** on the dashboard and set your timezone and DST. The default is UTC+2 (Cairo) with DST off.

## Usage

### Web dashboard

Open the board's IP address in a browser.

- **Home:** the light switch tile, the AC tile, an "Up next" card with the next routine, links to Routines and Time, and a small Lockdown button in the corner. A banner shows while a lockdown is running or the room is locked.
- **Routines:** the add/edit form is always at the top and your routines are listed below it, sorted by time. Tap **Edit** to load a routine into the form, or **Disable** / **Delete** to manage it. If you leave every day unticked, the routine runs every day.
- **Time:** shows the current time and active UTC offset, and lets you change the timezone and DST.
- **Lockdown:** a live countdown with a Cancel button. Once it finishes it shows "Lockdown active" with a Deactivate button.

| Route | Method | Action |
|---|---|---|
| `/` | GET | Home dashboard |
| `/lightToggle` | POST | Toggle the light |
| `/lightOn` | POST | Turn the light on |
| `/lightOff` | POST | Turn the light off |
| `/acToggle` | POST | Toggle the AC |
| `/routines` | GET | Routines page (`?edit=N` opens routine N in the form) |
| `/addRoutine` | POST | Add a routine (`time`, `action`, `d0`–`d6`) |
| `/updateRoutine` | POST | Save changes to routine `i` |
| `/toggleRoutine` | POST | Enable or disable routine `i` |
| `/deleteRoutine` | POST | Delete routine `i` |
| `/time` | GET | Time settings page |
| `/setTime` | POST | Save the timezone (`tz`, minutes from UTC) and DST (`dst`) |
| `/lockdown` | GET | Lockdown status page |
| `/lockdown` | POST | Start a lockdown (ignored if one is running or the room is already locked) |
| `/cancelLockdown` | POST | Cancel the countdown |
| `/deactivateLockdown` | POST | End a lockdown once the room is locked and turn the light on |
| `/lockStatus` | GET | JSON status: `active`, `count`, `result`, `inRoom` |
| `/log` | GET | Activity log page |
| `/logData` | GET | Activity log as JSON, newest first: `t` (time), `m` (event) |

### IR remote

| Remote button | Code | Action |
|---|---|---|
| Power | `BA45FF00` | Toggle the light |
| Func/Stop | `B847FF00` | Toggle the AC |

To use a different remote or button, call the `read()` helper in `loop()`, press the button, and read its code from the Serial Monitor. Then replace the code in `systemOn()`. The codes for the remote used in this project are listed in a comment at the bottom of the sketch.

### Lockdown

1. Press the button when leaving, or tap **Lockdown** on the dashboard and confirm. The light turns off and the display counts down from 9.
2. If the sensor still sees motion at 5 or at 0, the countdown restarts from 9.
3. To cancel, press the button again before it reaches 0, or tap **Cancel lockdown** on the lockdown page. The light turns back on.
4. When the countdown finishes, the room is locked. Motion in the room turns the light back on. Pressing the button or tapping **Deactivate lockdown** on the lockdown page does the same thing.

## Known limitations

- The web interface has no authentication, so anyone on your network can use it. (mk1 Remote adds a password.)
- If the PIR's hold-time potentiometer is set high, the sensor stays high long after you leave and the countdown keeps restarting. Turn the hold time down if it never finishes.
- The IR remote isn't read during the lockdown countdown. The web interface keeps working.
- DST isn't switched automatically. Toggle it on the Time page when the clocks change.
- GPIO 35 (motion sensor) has no pull-down resistor on the mk1 board, and the ESP32 has no internal pull-downs on that pin. If the sensor wire loses contact, the pin floats and can trigger the light. Solder a 10 kΩ resistor between the signal and ground pads of the sensor connector to fix this.
