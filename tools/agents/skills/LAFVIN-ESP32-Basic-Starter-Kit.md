# LAFVIN ESP32 Basic Starter Kit

Inventory and source notes for the kit shown in the supplied screenshot. The screenshot matches LAFVIN's product listing for the **Basic Starter Kit for ESP32 ESP-32S WiFi IoT Development Board**.

## Kit contents

The product listing names 21 line items. Their quantities add up to 95 pieces.

| Qty. | Part |
|---:|---|
| 1 | ESP32 development board |
| 1 | 0.96-inch OLED display |
| 1 | 830 tie-point solderless breadboard |
| 1 | Obstacle-avoidance module |
| 1 | Photosensitive-resistor module |
| 1 | DHT11 temperature-and-humidity module |
| 1 | HC-SR501 PIR motion sensor |
| 1 | 10 kΩ potentiometer |
| 1 | Micro-USB cable |
| 30 | Resistors, assorted 220 Ω / 1 kΩ / 10 kΩ values |
| 1 | Passive buzzer |
| 1 | Active buzzer |
| 1 | 5 V, 2-channel relay module |
| 6 | Button switches |
| 10 | Female-to-male Dupont jumper wires |
| 10 | Female-to-female Dupont jumper wires |
| 10 | Male-to-male Dupont jumper wires |
| 5 | Red LEDs |
| 5 | Yellow LEDs |
| 5 | Green LEDs |
| 2 | RGB LEDs |

**Inventory note:** The listing gives 30 resistors across 220 Ω, 1 kΩ, and 10 kΩ, but does not say how many of each value are included. Confirm the values with a meter or resistor color bands before using them in a circuit.

## Board details supported by the source

- LAFVIN markets the kit as an ESP32 / “ESP-32S” Wi-Fi IoT development-board kit.
- LAFVIN's tutorial index identifies the kit as **LA043 ESP32 Basic Starter Kit** and links to its tutorial download.
- The supplied LAFVIN manual uses an **ESP32 DEVKIT V1 reference board with 30 pins total (15 per header row)**. Its board illustration labels the module **ESP-WROOM-32** and the USB-to-UART bridge **CP2102**. It also shows a micro-USB connector, antenna, voltage regulator, EN/RESET and BOOT buttons, a blue onboard LED on GPIO2, and a red power indicator (PDF pp. 8, 11–12; printed folios 4, 7–8).
- The manual's DEVKIT V1 summary lists a dual-core, 32-bit ESP32; 2.4 GHz Wi-Fi up to 150 Mbit/s; Bluetooth LE and legacy Bluetooth; clock up to 240 MHz; 512 KB RAM; and 30 pins (depending on model). The manual's general ESP32 overview separately lists 520 KB SRAM. These are reference/overview figures, not a measured specification for every board shipped in the kit.
- The manual describes ESP32 peripheral capabilities including ADC, DAC, capacitive touch, I²C, UART, SPI, I²S, RMII, and PWM. Which pins are exposed and usable depends on the board version and pin configuration.

### Reference pinout: 30-pin ESP32 DEVKIT V1

This is the pin diagram in the supplied manual (PDF pp. 12–14; printed folios 8–10). Hold the board with its **component/module side facing you, USB connector at the bottom, and antenna at the top**. Read each side from top to bottom. `Dxx` labels used in the manual are GPIO numbers (`D23` = `GPIO23`, for example).

| Position, top to bottom | Left header | Right header |
|---:|---|---|
| 1 | EN | GPIO23 / D23 |
| 2 | GPIO36 / VP | GPIO22 / D22 |
| 3 | GPIO39 / VN | GPIO1 / TX0 |
| 4 | GPIO34 | GPIO3 / RX0 |
| 5 | GPIO35 | GPIO21 / D21 |
| 6 | GPIO32 | GPIO19 / D19 |
| 7 | GPIO33 | GPIO18 / D18 |
| 8 | GPIO25 / D25 | GPIO5 / D5 |
| 9 | GPIO26 / D26 | GPIO17 / TX2 |
| 10 | GPIO27 / D27 | GPIO16 / RX2 |
| 11 | GPIO14 / D14 | GPIO4 / D4 |
| 12 | GPIO12 / D12 | GPIO2 / D2 (onboard LED) |
| 13 | GPIO13 / D13 | GPIO15 / D15 |
| 14 | GND | GND |
| 15 | VIN | 3V3 |

**Check orientation and labels before wiring.** The pinout above is for the manual's reference board; use it only if the board in hand has the same 30-pin layout and silkscreen.

### Pin cautions called out in the manual

- **GPIO34, GPIO35, GPIO36, and GPIO39 are input-only.** The manual says these pins have no internal pull-up or pull-down resistors.
- **GPIO6–GPIO11 are connected to the module's SPI flash** and should not be used for project wiring.
- **Boot and serial pins need care:** GPIO0 must be LOW to enter flashing mode; GPIO2 is connected to the onboard LED and should be left floating or LOW for flashing; GPIO1/TX0 and GPIO3/RX0 are used by the serial interface; GPIO5 and GPIO15 are strapping pins; pulling GPIO12 HIGH can prevent boot.
- The manual's pinout labels VP as GPIO36 and VN as GPIO39. UART aliases shown are TX0=GPIO1, RX0=GPIO3, TX2=GPIO17, and RX2=GPIO16.

## Pinout and module specifications: not confirmed for this unit

The PDF provides a useful reference pinout, but the product listing still names the supplied part only as an “ESP32 Development Board.” The documentation does not guarantee that every kit revision uses the pictured ESP32 DEVKIT V1 layout. Confirm that the board in hand has the same module marking and printed header labels before using the reference pinout.

Not specified for every board in the kit:

- Whether the physical board/module is exactly the ESP-WROOM-32 and CP2102 version pictured in the manual, or a different revision.
- Exact flash and PSRAM capacity for the supplied module; the manual's general ESP32 overview discusses multiple chip variants.
- Exact header layout and pin labels on a particular physical unit if it differs from the reference board.
- OLED controller, resolution beyond the listed 0.96-inch size, I²C address, and supply requirements.
- Electrical interface details for the supplied sensor modules.

Do not use a pin map based only on the ESP32 family name. Check the labels printed on your board and module, then compare them with the manual and the intended wiring diagram.

## Do you need to find more information?

**For an inventory and the manual's 30-pin reference pinout: no.** The screenshot, LAFVIN listing, and supplied manual provide those details.

**To confirm that the reference pinout matches your physical board: check the module marking and both rows of printed pin labels.** If you share a clear close-up of the board, I can compare it with the manual. Exact module memory and OLED electrical details would still require the markings or datasheets for those specific parts.

## Sources

1. [LAFVIN product listing](https://lafvintech.com/products/lafvin-basic-starter-kit-for-esp32-esp-32s-wifi-i-ot-development-board-for-arduino-project-learning-kit-with-tutorials) — kit name and package list; matches the supplied screenshot.
2. [LAFVIN Tutorials Download Center](https://lafvintech.com/pages/tutorials3) — identifies the LA043 ESP32 Basic Starter Kit and links its tutorial download.
3. User-supplied **ESP32 Basic Starter Kit.pdf**, especially PDF pp. 8–16 (printed folios 4–12) — reference board, pinout, board features, and GPIO cautions.
4. [Espressif ESP32-WROOM-32 datasheet](https://documentation.espressif.com/esp32-wroom-32_datasheet_en.pdf) — consult only if the module on the physical board is confirmed to be ESP32-WROOM-32; its specifications should not be assumed from the kit listing alone.
