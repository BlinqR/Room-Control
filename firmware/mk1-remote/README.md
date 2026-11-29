# mk1 Remote

> **Status: in development.** There's no firmware in this folder yet. Use [mk1 Local](../mk1-local) for now.

Same features and hardware as [mk1 Local](../mk1-local), plus control from **anywhere with internet**, not just your home WiFi.

**Pick this one if** you want to control your room while you're away, or your network (for example a campus or dorm network) doesn't let you reach the board directly. If you only need control at home, mk1 Local is simpler.

## How it works

- The board connects out to a free MQTT broker ([HiveMQ Cloud](https://www.hivemq.com/products/mqtt-cloud-broker/)).
- The dashboard is hosted online on GitHub Pages ([web/remote](../../web/remote)) and has the same look as the local one.
- When you tap a button, the dashboard sends the command through the broker to the board, and status comes back the same way.
- Because the board connects out, you don't need port forwarding or a public IP.

## What you'll need

- Everything from mk1 Local
- A free HiveMQ Cloud account with a cluster and a username/password
- Your broker details added to the sketch

## Security

- The hosted page is public, but it can't control anything until you log in with your broker username and password. The page remembers you on each device.
- Your broker password is never stored in this repo.
- The board's local dashboard will also be password-protected.

Full setup steps will be added here when the firmware is released.
