# Freenove FNK0104B ESP32-S3 Display

Board reference for the **Freenove FNK0104B**, based on the supplied board PDFs and Freenove's model-specific documentation. The board-level PDF in the project describes the matching LCDWIKI **ES3C28P** 2.8-inch capacitive-touch design. This is the touch model.

## Identify the right variant

| Model | Screen | Touch | Display driver |
|---|---|---|---|
| **FNK0104B** (your board) | 2.8 in, 240 × 320 | Capacitive | ILI9341 / ILI9341V |
| FNK0104A | 2.8 in, 240 × 320 | No touch | ILI9341 |
| FNK0104N | 3.5 in, 320 × 480 | Touch | ST77922 |
| FNK0104S | 4.0 in, 320 × 480 | Touch | ST7796 family |

Use the **touch** Freenove material and the ILI9341 driver profile for FNK0104B. The ST77922 and ST7796 PDFs in the source folder describe other Freenove screen sizes, not this board.

## Board overview

| Item | Details for FNK0104B / matching ES3C28P documentation |
|---|---|
| Main controller | ESP32-S3R8, dual-core 32-bit Xtensa LX7, up to 240 MHz |
| Memory | 512 KB SRAM, 16 KB RTC SRAM, 8 MB OPI PSRAM, 16 MB external SPI flash |
| Wireless | 2.4 GHz Wi-Fi 802.11 b/g/n; Bluetooth LE |
| Screen | 2.8-inch IPS TFT, 240 × 320, 4-wire SPI, ILI9341V, 4 white backlight LEDs |
| Touch | FT6336G capacitive controller, I²C address `0x38`; single-touch on the 2.8-inch model |
| Audio | ES8311 audio codec, onboard MEMS microphone, speaker connector; the board schematic identifies an SC8002B speaker amplifier |
| Storage | MicroSD slot using a 4-bit SDIO interface |
| Status light | WS2812B addressable RGB LED |
| USB | USB Type-C, connected to the ESP32-S3 native USB interface for power, programming, and USB CDC serial |
| Battery | Optional 3.7 V lithium-polymer battery through a 1.25 mm 2-pin connector; Freenove says battery is not included |
| Expansion | 1.25 mm 4-pin GPIO connector and a separate 1.25 mm 4-pin I²C connector |
| Outline | 50 × 86 mm PCB; 78 × 42 mm mounting-hole spacing; four corner holes |

The LCDWIKI specification's SoC voltage range is 3.0–3.6 V; the completed board is powered from 5 V USB-C or its 3.7 V battery input. Do not confuse the chip supply with the board's USB input.

The LCDWIKI specification gives typical current values of 140 mA with only the display running and 560 mA with display, speaker, and battery charging active. It lists maximum speaker output as 1.5 W at 8 Ω or 2 W at 4 Ω. Treat these as the vendor's stated operating figures, not a guarantee for every program or load.

## Onboard pin allocation

### Display and touch

| Function | ESP32-S3 pin | Notes |
|---|---:|---|
| LCD chip select | GPIO10 | Active low |
| LCD data/command | GPIO46 | High = data; low = command |
| LCD SPI clock | GPIO12 | SCLK |
| LCD write data | GPIO11 | MOSI |
| LCD read data | GPIO13 | MISO |
| LCD reset | `CHIP_PU` / EN | Shared with the ESP32-S3 reset |
| LCD backlight | GPIO45 | High = on; low = off; PWM may dim it |
| Touch I²C data | GPIO16 | Shared with audio codec and I²C expansion |
| Touch I²C clock | GPIO15 | Shared with audio codec and I²C expansion |
| Touch reset | GPIO18 | Active low |
| Touch interrupt | GPIO17 | Goes low for a touch event |

The touch controller is present on FNK0104B / ES3C28P. The non-touch FNK0104A / ES3N28P does not have the FT6336G panel.

### Audio, storage, battery, and controls

| Function | ESP32-S3 pin | Notes |
|---|---:|---|
| Speaker amplifier enable | GPIO1 | Active low |
| Audio I²S master clock | GPIO4 | ES8311 audio path |
| Audio I²S bit clock | GPIO5 | ES8311 audio path |
| Audio I²S output data | GPIO6 | ESP32-S3 to codec |
| Audio left/right select | GPIO7 | High = right; low = left |
| Audio I²S input data | GPIO8 | Codec to ESP32-S3 |
| Audio codec I²C | GPIO16 SDA, GPIO15 SCL | Shared with touch and the external I²C connector; schematic labels codec address `0x18` |
| RGB LED | GPIO42 | WS2812B single-wire control |
| MicroSD clock | GPIO38 | 4-bit SDIO |
| MicroSD command | GPIO40 | 4-bit SDIO |
| MicroSD data | GPIO39, GPIO41, GPIO48, GPIO47 | DATA0–DATA3, respectively |
| Battery voltage sense | GPIO9 | Onboard 1:2 divider; the schematic uses two 200 kΩ resistors |
| BOOT button | GPIO0 | Hold during power-up for download mode |
| Reset | `CHIP_PU` | Also resets the LCD |
| Native USB D− / D+ | GPIO19 / GPIO20 | USB data pair |
| UART0 | GPIO43 TX0, GPIO44 RX0 | Also available at the serial connector |

### Expansion connectors

| Connector | Known signals | Important detail |
|---|---|---|
| Expanded GPIO, 1.25 mm 4-pin | GPIO2, GPIO3, GPIO14, GPIO21 | Can also be used for an SPI peripheral. The supplied spec does not state the connector's pin order. |
| I²C, 1.25 mm 4-pin | GPIO16 SDA, GPIO15 SCL | Shared with the FT6336G touch controller and ES8311 codec. Do not assume a pin order from the connector shape. |
| UART, 1.25 mm 4-pin | GPIO43 TX0, GPIO44 RX0 | For an external USB-to-serial adapter; the online manual/schematic should be checked for cable pin order. |
| Speaker, 1.25 mm 2-pin | SP+ / SP− | Use a speaker within the board's stated rating. |
| Battery, 1.25 mm 2-pin | BAT+ / GND | Confirm polarity from the board silkscreen and cable colors before connecting. |
| USB Type-C | Native USB D−/D+ | Enable **USB CDC On Boot** for a virtual serial port in Arduino IDE. |

The expansion connectors are small JST-style connectors, not a standard solderless-breadboard header. Match wiring by the board's GPIO labels and the official connector diagram, not by guessed connector orientation.

## Pins already committed to onboard hardware

- **GPIO26–GPIO37** are allocated to the OPI PSRAM and external flash interface. Treat them as reserved; they are not general-purpose expansion pins on this board.
- **GPIO10–GPIO13, GPIO45, GPIO46** serve the display.
- **GPIO15 and GPIO16** serve the shared I²C bus. They are only available as ordinary GPIO when the touch/audio/I²C functions are not being used.
- **GPIO19 and GPIO20** serve native USB.
- **GPIO43 and GPIO44** are UART0 and may be in use by the serial connector or console.
- **GPIO0** is the BOOT/download-mode button pin.

For add-on wiring, the cleanest documented general-purpose pins are the four on the **Expanded GPIO** connector: GPIO2, GPIO3, GPIO14, and GPIO21.

## Setup and recovery notes

- Use Freenove's **FNK0104B touch** examples. Their default 2.8-inch code profile is `FNK0104AB_2P8_240x320_ILI9341`; the documentation also lists non-touch and larger-display profiles.
- In Arduino IDE, Freenove's guide uses **ESP32S3 Dev Module** and asks you to enable **USB CDC On Boot**. Install the bundled library versions from Freenove's code package; its guide warns that upgrading some bundled libraries can break example builds.
- For bootloader recovery, hold BOOT while connecting USB and release it after connection. Or, while powered, hold BOOT, tap RESET, release RESET, then release BOOT.
- The display backlight is controlled separately on GPIO45. If a program uploads but the screen stays dark, check that the program configures the backlight pin high.
- The MicroSD card and battery are optional accessories; Freenove says they are not included.
- Freenove documents an online browser-based board test at [freenove.com/flasher](https://freenove.com/flasher) for supported board models.

## Documentation conflicts and limits

- **Screen driver:** The FNK0104B model page and the ES3C28P module specification say 2.8-inch, 240 × 320, ILI9341/ILI9341V. The included ST77922 and ST7796S datasheets are for other screen sizes in the FNK0104 family.
- **Speaker amplifier:** The supplied `FM8002E.pdf` is not the amplifier named by the board schematic. The LCDWIKI schematic identifies **SC8002B**. Use the SC8002B marking/schematic for this board; the SC8002B datasheet is not in the supplied folder.
- **Bluetooth:** The module specification claims Bluetooth BR/EDR and BLE, but Espressif's ESP32-S3 specification describes Bluetooth LE. Do not rely on Classic Bluetooth from the module-sheet wording.
- **UART description typo:** The module PDF labels GPIO43 as TX0 and GPIO44 as RX0, but its prose calls both “receive.” The schematic net names and pin aliases support GPIO43 = TX0 and GPIO44 = RX0.
- **Document reuse/filename errors:** The local main PDF is named `ES3C28P_ES2N28P...`, while its title/body use ES3C28P and ES3N28P. Its connector-figure caption says `E32R28T`; treat that as a reused figure label, not your board model.
- **Thickness varies by document:** The local spec table lists 5.6 mm for the touch module; the outline drawing and LCDWIKI product page show 10.6 mm overall. Use the outline drawing for enclosure work and measure your unit before finalizing a case.
- **Connector pin order:** The main specification identifies the signals on each connector but does not provide a clear pin-1 order for the 4-pin connectors. Confirm with the board silkscreen, schematic, and included 4-pin cable before applying power.

## Source documents

- User-supplied `references/Next Board/ES3C28P_ES2N28P_Specification_V1.0.pdf` — matching 2.8-inch ES3C28P touch model; pin allocations and board specifications.
- User-supplied `references/Next Board/ILI9341V_DataSheet.pdf` — matching display-controller family.
- User-supplied `references/Next Board/D-FT6336G-DataSheet-V1.0.pdf` — touch-controller datasheet for the touch version.
- User-supplied ESP32-S3 datasheet and technical reference manual — SoC-level references, not board-specific connector maps.
- [Freenove FNK0104 model guide](https://docs.freenove.com/projects/fnk0104/en/latest/fnk0104/codes/MAIN/Freenove_ESP32S3_Display.html) and [official Freenove source repository](https://github.com/Freenove/Freenove_ESP32_S3_Display).
- [LCDWIKI product page](https://lcdwiki.com/2.8inch_ESP32-S3_Display) and [LCDWIKI board schematic](https://www.lcdwiki.com/res/ES3C28P/2.8inch_ESP32-S3_Display_Schematic.pdf).
