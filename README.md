# X-Mas Lights

WiFi controller for WS2811 / WS2812B LED strips on an ESP32-C6, with a web page
and Apple Home (HomeKit) support.

DIY guide (ESP8266 version, in Ukrainian): https://meow.kyiv.ua/%d1%81%d0%b2%d1%8f%d1%82%d0%ba%d0%be%d0%b2%d0%b0-%d0%b3%d1%96%d1%80%d0%bb%d1%8f%d0%bd%d0%b4%d0%b0-%d0%bd%d0%b0-%d0%b0%d0%b4%d1%80%d0%b5%d1%81%d0%bd%d1%96%d0%b9-%d0%bb%d0%b5%d0%bd%d1%82%d1%96-%d0%b7/diy/

The old ESP8266 code is kept under the git tag `esp8266-final-legacy`.

## Hardware

- ESP32-C6 board, 4 MB flash, RGB LED on GPIO8, BOOT button on GPIO9
- Strip data on GPIO14, common ground with the strip power supply

## Configure

    cp main/config.h-sample main/config.h

| Setting | Meaning |
|---|---|
| `NUM_LEDS` | number of LEDs |
| `LEDSTRIP` | defined: WS2812B, GRB. Commented out: WS2811, RGB |
| `LED_DATA_PIN` | strip data pin |
| `MAX_MILLIAMPS` | current limit of the strip at 5 V, dims it when needed |
| `HOMEKIT` | comment out to build without HomeKit |
| `OTAKEY` | password for updates over WiFi, change it |

`main/config.h` is not in git, keep it that way.

## Build and flash

Needs ESP-IDF 5.5. The Arduino core is downloaded on the first build.

    . <path to esp-idf>/export.sh
    idf.py build
    idf.py -p <port> flash

Later updates over WiFi:

    idf.py build
    ./upload-ota.sh <board ip>

If the board does not start after a USB flash, unplug it and plug it in again.

## First start

1. The board opens the WiFi network `Mazy-IoT-Lights-...` (LED is red).
2. Join it, choose your network and enter the password.
3. Open the board's IP address in a browser.
4. For Apple Home, scan the QR code in the settings tab. It is shown only while
   the board is not paired.

The board joins with WPA2, so a WPA3-only network does not work. The setup page
closes after 60 seconds and the board then stays reachable on its own network
at 10.0.0.10. If a WiFi network is saved, it keeps trying to join it.

## Onboard LED

| Light | Meaning |
|---|---|
| red | own WiFi network is up |
| blue blink | connecting, no WiFi, or update running |
| orange blink | HomeKit is not paired |
| green flash | web or HomeKit action |
| off | connected and paired |

## BOOT button

| Presses in a row | Action |
|---|---|
| 1 | next effect |
| 3 | on / off |
| 10 | erase WiFi, HomeKit pairing and settings |

## Web page

The page source is `lib/html/template.html`. After changing it:

    cd lib/html && node parse.js

The page has no password: anyone on your network can control and reset the
lights.

## Libraries

FastLED, HomeSpan and WiFiManager are included in `components/` under their own
licenses.
