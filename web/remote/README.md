# Remote dashboard

> **Status: beta.**

The hosted web dashboard for [mk1 Remote](../../firmware/mk1-remote). It's published with GitHub Pages and talks to the board through an MQTT broker, so it works from anywhere.

You only need this if you use mk1 Remote. [mk1 Local](../../firmware/mk1-local) serves its own dashboard straight from the board.

- `index.html`: the page and theme (same look as the board's dashboard)
- `app.js`: the logic. It connects to EMQX Cloud over secure WebSockets (port 8084) using [MQTT.js](https://github.com/mqttjs/MQTT.js).

The [Deploy remote dashboard](../../.github/workflows/pages.yml) workflow publishes this folder whenever it changes. Setup steps are in the [mk1 Remote README](../../firmware/mk1-remote#3-dashboard).
