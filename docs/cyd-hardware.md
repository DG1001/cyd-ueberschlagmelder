> Stand: 18.12.2026 · Quelle: Messungen am eigenen Gerät (Claude-Code-Sitzung) und Community-Doku witnessmenow/ESP32-Cheap-Yellow-Display (README, PINS.md, cyd.md, TROUBLESHOOTING.md, DisplayConfig/CYD2USB/User_Setup.h) · Status: am Gerät geprüft, wo „geprüft“ steht

# CYD-Hardware: gesicherte Fakten

## Unser Exemplar
| Punkt | Wert | Beleg |
|---|---|---|
| Variante | **CYD2USB** (Micro-USB + USB-C), Aufdruck ESP32-2432S028 | geprüft |
| Chip | ESP32-D0WD-V3 rev 3.1, 40-MHz-Quarz, 4 MB Flash | esptool, geprüft |
| USB-Seriell | CH340. Der COM-Port wechselt nach dem Umstecken (bisher COM14, COM4) | geprüft |
| Display-Controller | **ST7789**, RDDID liefert `0x858552`, ID4 (0xD3) liefert 0 | geprüft |
| Querformat + Farbe | **MADCTL = 0xA0** (MY + MV, RGB). Mit 0x28 läuft der Text von rechts nach links, mit 0xA8 (BGR) sind Rot und Blau vertauscht. Mit 0xA0 und INVOFF: Hintergrund schwarz, ALARM rot | geprüft |
| Farbinversion | **aus** (INVOFF), wie in der Community-Konfiguration. Mit INVON war der Hintergrund weiß und die Schrift weiß auf Gelb | geprüft |
| Falle beim Prüfen | „Kopfzeile ist rot“ bestätigt die Farben nicht: Sind Inversion *und* RGB/BGR falsch, erscheint das Gelb von IMPULSE als Rot. Immer nach der **Hintergrundfarbe** fragen (soll schwarz sein) | Lehre |
| MADCTL zur Laufzeit ändern | wirkte nicht zuverlässig, erst nach Neustart (`M RESTART`) | beobachtet |
| Touch XPT2046 | CLK 25, MOSI 32, MISO 39, CS 33, IRQ 36 (wie beim Original). Ohne Berührung: IRQ 1, z ≈ 5. Mit Berührung: IRQ 0, z ≈ 1000 | geprüft |
| microSD | VSPI: CS 5, SCK 18, MOSI 23, MISO 19 | Community |

## Fallstricke
- **SD-Init ohne Karte beschädigt das Display**, wenn sie *nach* der Display-Initialisierung läuft: Danach kommt keine SPI-Übertragung mehr am Display an. Deshalb die SD zuerst initialisieren (in `melder_main.c` umgesetzt). Geprüft.
- **`burst_serial_init()` aus esp-sdr** ruft `burst_gpio_init()` auf, und das schaltet *alle* freien GPIOs ab und reserviert sie. Im Melder deshalb nicht aufrufen.
- **USB-C auf USB-C geht nicht**, weil am CYD2USB die CC-Widerstände fehlen. Ein Kabel von USB-A auf USB-C verwenden (Community).
- **GPIO 21** ist das Hintergrundlicht und liegt zusätzlich an P3, dort nichts anschließen (Community).
- **„Wrong boot mode (0x13)“** beim Flashen: C5 (EN gegen GND) von 0,1 µF auf 1–10 µF vergrößern (Community, bei uns bisher nicht aufgetreten).
- Mit ESP-IDF 6.2 unter Windows bricht der erste Build oft mit „Permission denied … .cdep“ ab (esp-idf-configdep). Einfach noch einmal bauen.
- Komponenten-Abhängigkeiten in `main/CMakeLists.txt` nicht an `CONFIG_*` knüpfen: Sie werden in einem frühen Durchlauf ohne sdkconfig ermittelt.

## Pins (alle Varianten laut Community)
Display HSPI: MOSI 13, MISO 12, SCK 14, CS 15, DC 2, RST an EN, BL 21 (high = an) · RGB-LED aktiv low: R 4, G 16, B 17 · Lautsprecher 26 (Verstärker) · LDR 34 · frei: 22, 27, 35 (nur Eingang)
