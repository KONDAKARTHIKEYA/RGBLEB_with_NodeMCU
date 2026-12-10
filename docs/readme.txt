## Wiring Diagram

![ESP8266 WS2811 Wiring Diagram](docs/wiring_diagram.png)

> **Note:** The diagram artwork shows a WS2812B-style strip, which shares the exact same 3-pin (`+5V`, `DIN`, `GND`) wiring as a 5V 50-LED WS2811 strip. If using a **12V** WS2811 strip, connect `+12V` only to the strip (do not connect `+12V` to NodeMCU `VIN`) while keeping `GND` shared between the power supply and NodeMCU.

better use an different power supplys for esp8266 & LED (connect the GND for nodeMCU)