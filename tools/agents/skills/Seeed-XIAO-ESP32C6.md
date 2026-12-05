# Seeed Studio XIAO ESP32C6

Board reference based on the supplied screenshot and Seeed Studio's [Getting Started with XIAO ESP32C6](https://wiki.seeedstudio.com/xiao_esp32c6_getting_started/) documentation.

## Board overview

| Item | Documented details |
|---|---|
| Board | Seeed Studio XIAO ESP32C6 |
| SoC | Espressif ESP32-C6 |
| Processor | High-performance 32-bit RISC-V core up to 160 MHz, plus low-power 32-bit RISC-V core up to 20 MHz |
| Memory | 512 KB SRAM and 4 MB flash, per Seeed's board specification |
| Wireless | 2.4 GHz Wi-Fi 6; Bluetooth LE; IEEE 802.15.4 for Thread and Zigbee |
| GPIO/peripherals | 11 GPIO with PWM; 7 ADC; UART, low-power UART, I²C, low-power I²C, SPI, and SDIO |
| Dimensions | 21 × 17.8 mm |
| USB power | USB Type-C, 5 V input |
| Battery power | BAT input for a rechargeable 3.7 V lithium battery; onboard charging/power management |
| Temperature | -40°C to 85°C |
| Indicators/buttons | User LED on GPIO15, battery/charge indicator, Reset and Boot buttons |
| Antenna | Built-in ceramic antenna and external U.FL antenna connection, selected by the RF switch |

Seeed gives typical current values at a 3.8 V supply of 30 mA in modem-sleep, 3.1 mA in light-sleep, and 15 μA in deep sleep. Actual consumption depends on radio use, firmware, and board conditions.

### Bluetooth version note

Seeed's introduction calls out Bluetooth 5.3, while its comparison table says Bluetooth Low Energy 5.0. Espressif's ESP32-C6 page describes Bluetooth 5 LE without specifying 5.3. Treat the exact Bluetooth version as unresolved in the board page and check the current module/SDK documentation for a project that depends on a specific version.

## Pin map

`D0`–`D10` are Seeed's board pin names. The chip GPIO mapping and main functions below follow Seeed's pin map. For pad placement, use the [front and back board diagrams](https://wiki.seeedstudio.com/xiao_esp32c6_getting_started/#hardware-overview) and match the silkscreen on your board.

| XIAO pin | ESP32-C6 pin | Main function / alternate function |
|---|---|---|
| 5V | VBUS | Power input/output |
| GND | — | Ground |
| 3V3 | 3V3_OUT | 3.3 V power output |
| D0 | GPIO0 | Analog input / ADC; LP_GPIO0 |
| D1 | GPIO1 | Analog input / ADC; LP_GPIO1 |
| D2 | GPIO2 | Analog input / ADC; LP_GPIO2 |
| D3 | GPIO21 | Digital GPIO; SDIO_DATA1 |
| D4 | GPIO22 | SDA / I²C data; SDIO_DATA2 |
| D5 | GPIO23 | SCL / I²C clock; SDIO_DATA3 |
| D6 | GPIO16 | TX / UART transmit |
| D7 | GPIO17 | RX / UART receive |
| D8 | GPIO19 | SCK / SPI clock |
| D9 | GPIO20 | MISO / SPI data |
| D10 | GPIO18 | MOSI / SPI data |

### Additional control and board signals

These signals appear in Seeed's full pin map. They include board-control and JTAG assignments; do not assume each is a normal edge-header pin.

| Signal | ESP32-C6 pin | Documented use |
|---|---|---|
| MTDO | GPIO7 | JTAG |
| MTDI | GPIO5 | JTAG, ADC |
| MTCK | GPIO6 | JTAG, ADC |
| MTMS | GPIO4 | JTAG, ADC |
| EN | CHIP_PU | Reset/enable |
| Boot | GPIO9 | Enter boot mode |
| RF Switch Port Select | GPIO14 | Select built-in or external antenna |
| RF Switch Power | GPIO3 | RF switch control/power enable |
| Light | GPIO15 | User LED |

## Board-specific behavior and cautions

- **Antenna selection:** GPIO3 must be LOW to enable RF switch control. GPIO14 LOW selects the built-in ceramic antenna (default); GPIO14 HIGH selects the external U.FL antenna. GPIO3 and GPIO14 are therefore used for antenna control when this feature is enabled.
- **Battery connection:** Seeed recommends a qualified rechargeable 3.7 V lithium battery. The battery-pad note identifies the negative pad near D8 and the positive pad near D5. Confirm polarity against the board markings before soldering. When running from battery, the 5V pin has no voltage.
- **Battery voltage reading:** The guide says to solder a 200 kΩ resistor in a 1:2 divider configuration to monitor battery voltage on A0, which maps to D0 / GPIO0. Do not connect the battery voltage directly to an ADC pin.
- **Headers:** The board is shipped without soldered pin headers by default. Solder headers before using a breadboard or expansion board.
- **USB cable:** Use a USB-C cable that supports data as well as power for programming.
- **Bootloader recovery:** Hold Boot while connecting the USB data cable, then release Boot. Seeed also documents holding Boot during power-up and tapping Reset once.
- **Arduino setup:** Seeed recommends Arduino IDE and an ESP32 Arduino board package newer than 3.0.0; select the `XIAO_ESP32C6` variant.

## What is still unspecified or needs physical confirmation?

The screenshot and Seeed documentation identify the board model and provide its pin map, so a separate board/module identification is not needed. Check the actual silkscreen before wiring if the board is a clone or has a different hardware revision. The documentation also does not settle the Bluetooth version wording (5.3 vs 5.0) or give one fixed current draw for every workload.

## Sources

1. [Seeed Studio: Getting Started with XIAO ESP32C6](https://wiki.seeedstudio.com/xiao_esp32c6_getting_started/) — board specifications, pin map, RF switch, setup, battery guidance, and current figures.
2. [Espressif: ESP32-C6 SoC](https://www.espressif.com/en/products/socs/esp32-c6) — SoC processor, memory, wireless features, and peripheral overview.
