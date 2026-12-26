# ESP8266 Wi-Fi recovery (3.1.4-k8.3)

This branch starts at upstream 3.1.4. The tested build target is `emonesp`
(HUZZAH, 4 MB, 80 MHz). No SSID, credentials, AP addresses or channel
list are built into the firmware. Existing CT topics and stored settings
keep the 3.1.4 format.

## Station behaviour

* Start with the SDK's normal SSID association. On loss, allow the SDK
  to recover, then retry without a BSSID after 5, 10, 20 and subsequently
  30 seconds between attempts. Configured stations keep retrying
  indefinitely. An outage never opens the setup AP. Setup remains available
  at first boot or by releasing the physical button after five seconds and
  before ten seconds. Ten seconds triggers factory reset. The setup AP is
  open by default. Check button access before changing credentials.
  On boards sharing GPIO0 between the LED and button, only the input sample
  counts as a press. Short presses toggle the output on release. Setup and
  reset holds do not toggle the output first. Uploads suppress button actions.
* Sample RSSI every 30 seconds. Two consecutive samples below −75 dBm
  allow an asynchronous scan across all supported channels for the configured
  SSID. Only a different WPA2 or WPA/WPA2 mixed PSK radio at least 8 dB
  stronger can trigger a move. A weak link alone never forces a disconnect.
  A selected BSSID is held in RAM only. Ordinary recovery clears it.
* Wait ten minutes between automatic scans, even when there is no better
  candidate. Skip automatic scans during OTA, web scanning and when the
  free heap is below 16,000 bytes or the largest free block below 4,096 bytes.
  The SDK allocates its own scan results. The application walks them once
  in the callback and saves only the strongest candidate. A scan can still
  briefly interrupt packet reception while the radio visits other channels.
* The browser scan lists up to 12 strongest entries and may return fewer
  under memory pressure. This limit does not affect automatic roaming.
  The Arduino web scan still allocates its result array. Offline recovery
  waits at most 15 seconds for an in-progress browser scan.
* The existing MQTT loop reconnects independently. Broker outages alone
  never cause roaming. MQTT waits five seconds after each attempt. The
  PubSubClient socket timeout is two seconds. An oversized CONNECT is
  rejected before writing to its packet buffer. Failed time
  server updates are throttled to one attempt per 30 seconds and skipped
  offline. Individual DNS and network calls can still block. This firmware
  does not buffer measurements offline. In Timer mode the output stays
  off until the first successful time sync after boot. Manual On and Off
  are independent of clock sync.
* HTTP firmware uploads use the configured web login if set. An incomplete
  upload is discarded on disconnect or after 30 seconds with no writes.
  A request can upload one file. ArduinoOTA polling pauses during the
  HTTP upload and while waiting for restart. These checks cover the
  web uploader. They do not add authentication to the separate ArduinoOTA
  service or provide firmware signature verification.

## Diagnostics

GET `/status` adds `wifi_bssid` and `wifi_channel` while associated, plus
`wifi_uptime` (seconds since boot), `wifi_reconnects` (IP acquisitions after
the first) and `wifi_disconnect_reason` (last SDK reason code, initially 0).
`srssi` remains in dBm. The existing web page need not be rebuilt.

When MQTT is enabled and connected, a report runs once per minute, one
field per loop pass. Under the configured MQTT base topic the suffixes are
`wifi/rssi`, `wifi/bssid`, `wifi/channel`, `wifi/uptime`, `wifi/reconnects`
and `wifi/disconnect_reason`. Do not share a base topic between sensors.
Topics that cannot fit the 96-byte topic buffer are skipped.

## Build and verification

With Python 3.12 and PlatformIO Core 6.2.0, from the project root:

```sh
python3.12 -m venv .venv
.venv/bin/python -m pip install platformio==6.2.0
.venv/bin/pio run -e emonesp
for test in tests/*_test.cpp; do
  c++ -std=c++11 -Wall -Wextra -Werror "$test" -o /tmp/emon-wifi-test &&
    /tmp/emon-wifi-test || exit 1
done
```

The output is `.pio/build/emonesp/firmware.bin`. The branch's first commit
pins the legacy dependencies and can be used as a comparison build.
Host tests cover button handling, scan ranking, MQTT packet bounds, reconnect and
deferred timers, and HTTP upload session state. Hardware and transport
behaviour still need bench testing.

Before installing, confirm the board, flash layout and GPIO assignments,
save settings privately and have a known-working recovery image available.
On a bench unit, check CT publications, RSSI, free heap during a scan,
MQTT recovery after AP loss, and continued retries after prolonged loss. Verify that a cancelled HTTP
upload releases the updater and that a valid upload boots successfully. Test
two radios advertising the same SSID on different channels, including
an unavailable candidate. Check both the 8 dB margin and ten-minute
cooldown before deploying to a remote installation.
