> Herkunft: Frederik mit Claude Code · Stand: 19.12.2026 · Quelle: Claude-Code-Sitzung am CYD2USB (COM4/COM14), Messwerte vom Gerät · Status: laufend fortgeschrieben

# Devlog Überschlagmelder (CYD)

## Ziel und Prüfkriterien
Ein eigenständiges Gerät mit Anzeige soll Hochspannungsüberschläge und starke Funkenentladungen an einer Hochspannungsanlage über ihre breitbandige Abstrahlung im GHz-Bereich erkennen, zählen und mit Zeitstempel protokollieren. Es meldet Häufungen; ein lückenloser Zähler ist es nicht, weil der klassische ESP32 nur Schnappschüsse aufnimmt.

**Vorprüfung (Machbarkeit):** Ein Piezo-Gasanzünder muss in 1 m mindestens 15 dB über dem Rauschen sichtbar sein. Andernfalls ist der Ansatz mit dem CYD erledigt.

| Nr. | Prüfung | erwartet |
|---|---|---|
| A1 | Zeitabdeckung im Melderbetrieb | wird angezeigt, Ziel ≥ 10 % |
| A2 | Displayaktivität an/aus | Rauschboden ändert sich um ≤ 1 dB, keine Impulse durch eigenes Zeichnen |
| A3 | ruhiger Raum, 10 min | 0 Alarme, Impulsrate nahe 0 |
| A4 | Gasanzünder in 1 m | Erkennung ≈ Zeitabdeckung bei Einzelfunken; bei schneller Folge Alarm in < 5 s |
| A5 | Handy (Telefonat, Streaming) daneben, WLAN-Last | als „Funk“ gezählt, kein Alarm |
| A6 | Neustart | Einstellungen bleiben |
| A7 | CSV über 1 h | keine Lücken in den Sekundenzeilen, Zeitstempel monoton |

## 18.12.2026: von null bis Vorprüfung bestanden

### Aufsetzen
- Gerät: ESP32-D0WD-V3 rev 3.1, CH340, 4 MB Flash. Es ist die Variante **CYD2USB** mit ST7789 (Details: [docs/cyd-hardware.md](docs/cyd-hardware.md)).
- ESP-IDF auf dem esp-sdr-Commit `25fe69f9…` (IDF 6.2) in `%USERPROFILE%\esp\esp-idf-sdr`, Werkzeuge in `%USERPROFILE%\.espressif-sdr`.
  - Unter Windows bricht der Build oft mit „Permission denied … .cdep“ ab (Wettlauf in esp-idf-configdep). Ein erneuter Aufruf hilft, mit `ninja -j 2` tritt er kaum auf.
- Abgeleitet von ESPARGOS/esp-sdr (Remote `upstream`, Basis `3ab3b65`), eigenes Repo DG1001/cyd-ueberschlagmelder.

### Architektur
- `receiver.c` bleibt unverändert bis auf den Umschalter. `melder_glue.inc` wird am Ende eingebunden und macht `tune_rx`, `apply_gain`, `acquire_iq` usw. über `melder.h` zugänglich.
- **Nicht** `burst_serial_init()` aufrufen: Es ruft `burst_gpio_init()` auf, und das deaktiviert und reserviert alle freien GPIOs. UART0 richtet die Anwendung selbst ein (115200 Bd). Der Upstream-Befehlsparser bleibt als Debug-Durchreiche erreichbar.
- Komponenten-Abhängigkeiten in `main/CMakeLists.txt` dürfen nicht an `CONFIG_*` hängen, weil der Abhängigkeitslauf ohne sdkconfig stattfindet. Deshalb hängen sie an `IDF_TARGET == esp32`.
- Display: eigener SPI-Treiber (kein LVGL, kein esp_lcd, der Component-Manager ist in esp-sdr abgeschaltet). Touch per Bit-Banging, SD über VSPI, alles streng zwischen den Aufnahmen.

### Laufzeit / Zeitabdeckung
| Stand | Aufnahme | Auswertung | Schnappschüsse/s | Abdeckung |
|---|---|---|---|---|
| erste Version | 1077 µs | 1614 µs | 355 | 7,3 % |
| Prüfmuster dünn, Auswertung blockweise | 271 µs | 930 µs | 781 | **16 %** |

- Upstream-`acquire_iq` beschreibt und prüft alle 16 384 Wörter mit einem Prüfmuster (≈ 0,5 ms). `acquire_sparse` setzt es nur in jedes 128. Wort und in die Wörter um das Ende. Gleicher Rauschboden nachgewiesen: P = 38,5 gegen 38,7 LSB², Blockmittel gleichmäßig (`M FULLCHECK`, `M BLOCKS`).
- Auswertung: Je Block von 2048 Werten wird in 32 Bit summiert und das Maximum gebildet, ohne Verzweigung je Wert. Wert für Wert durchsucht werden nur Blöcke mit Treffer.

### Display und Touch (am Gerät ermittelt)
- **SD-Init ohne Karte nach dem Display-Init:** Danach kam keine Display-Übertragung mehr an, nur das Startbild blieb stehen. Lösung: die SD zuerst initialisieren.
- MADCTL: 0x28 ergab Text von rechts nach links, 0xA8 die richtige Richtung, aber Rot und Blau vertauscht. Richtig ist **0xA0** mit **Inversion aus**.
  - Lehre: „Kopfzeile ist rot“ beweist nichts. Sind Inversion und BGR beide falsch, erscheint das Gelb von IMPULSE als Rot. Besser nach der Hintergrundfarbe fragen.
- Touch: `M TCALIB` mit 4 Zielkreuzen, die Achsen sind getauscht. Ergebnis `M TCAL 3817 136 3849 281 1`, die Punkte liegen unter dem Finger.

### Funkumgebung am Laborplatz
- `M SCAN` von 1850 bis 2750 MHz:
  - 2080–2160 MHz: LTE-B1-Downlink, die OFDM-Spitzen erscheinen als Tausende „Impulse“/s.
  - 2360–2530 MHz: WLAN/BT, bei 2430 und 2490 übersteuert.
  - ruhig: 1900–2060, 2170–2330 und 2540–2750 MHz.
- 2240–2250 MHz (ursprünglich gewählt) zeigte wellenartige Impulsfluten, vermutlich eingefaltetes LTE (flache Filterflanke). Gewechselt auf **2300 MHz**.
- Der Rauschteppich schwankt über Minuten um bis zu 5 dB, bei gleicher Verstärkung P0 zwischen 22 und 64 LSB². Schon wenige dB mehr Rauschen erzeugen bei K = 30 massenhaft Überschreitungen.
  - Lösung: **örtliche Schwelle** K · max(P0, Median der 8 Blockmittel des Schnappschusses).
- Danach bleibt ein Teppich schwacher echter Kleinimpulse: bei K = 30 92 Ereignisse in 120 s, Spitzen 14–21 dB, Breite unter 5 Werte. Vermutete Quelle: Notebook, USB oder das CYD selbst, noch ungeprüft.
- Die Ereigniszeilen über UART sind nicht die Ursache (`M CSV 0/1`: gleiche Rate).

### Verstärkung
- `M GAINSWEEP` bei 2250 MHz: monoton, 0–81. Code 46 ergibt ≈ 5 LSB rms. Zwischen 52 und 53 springt sie um ≈ 4 dB (Stufe der LNA-Tabelle). Ab Code 70 liegt das Rauschen über 100 LSB rms.

### Vorprüfung: Piezo-Zünder (2300 MHz, Verstärkung 46, K = 30 für die Messung)
| Abstand | Spitzen | erkannt (≥ 25 dB) von 20 Klicks |
|---|---|---|
| 0,5 m | 30–38 dB, 2× übersteuert | 12 |
| 1 m | 29–40 dB, 4× übersteuert | 18 |
| 3 m | 27–34 dB | 6 |
| ohne Zünder | bis 22 dB | – |

- **Abbruchkriterium (≥ 15 dB in 1 m) weit erfüllt.** Die Erkennungsquote liegt über der Zeitabdeckung (16 %), offenbar zündet ein Piezo-Funke mehrfach über einige Millisekunden.
- Schwelle am Platz auf **K = 250 (24 dB)** gesetzt (Lücke zwischen 22 und 27 dB). Ergebnis: 0 Ereignisse in 60 s ohne Zünder. Die Werksvorgabe bleibt K = 30 (15 dB).

### Abnahme A2 und A3 (2300 MHz, Verstärkung 46, K = 250)
- **A2 bestanden:** `M A2` dreimal ausgeführt, je 100 Schnappschüsse ohne und mit Vollbild-Zeichnen dazwischen. Die Differenz lag zwischen −0,04 und +0,02 dB, in keinem Durchgang gab es einen Lauf oder Impuls.
- **A3, 1. Versuch, nicht bestanden:** 10 min ruhig, Notebook mit WLAN (YouTube) daneben. Ergebnis: 6 Alarme, 85 Ereignisse mit 24–29 dB, Funk und Unklar 0.
  - Befund: Breite 1 Wert (59×), 2 (19×), 3 (6×). Die Zeitpunkte folgen streng einem Takt von **1,2926 s** (bzw. 0,6463 s), 84 von 85 in einer Phase (R = 0,98).
  - Die Zünder-Funken sind dagegen typisch 4–13 Werte breit (35 von 37 haben ≥ 4).
  - Deutung: ein interner periodischer Vorgang im ESP32 (PHY-Hintergrundkalibrierung, laut esp-sdr-README ist die Firmware nicht völlig funkstill, oder ein Glitch im Aufnahmepfad), kein HF-Impuls. Ein echter Breitbandimpuls wird vom 67-MHz-Filter auf ≥ 2–3 Werte verschmiert.
- Neue Klasse **Nadel** (Lauf schmaler als die Mindestbreite): wird gezählt (Statusspalte `nadeln`), löst aber nichts aus. Einstellbar mit `M MINW n` (eigener NVS-Schlüssel `minw`).
- **A3, 2. Versuch mit Mindestbreite 3, bestanden:** 0 Alarme, 544 s ruhig / 57 s gelb, 6 Ereignisse (0,06/s bezogen), 81 Nadeln aussortiert.
  - Die 6 Reste (alle Breite 3) liegen ebenfalls exakt auf der Phase des 1,29-s-Takts (R = 1,00). Danach **Mindestbreite 4** gesetzt (kostet etwa 2 von 37 Zünder-Funken).

### Abnahme A4, A5, A6 (Mindestbreite 4, sonst wie oben)
- **A6 bestanden:** Nach `M RESTART` und nach einem Hardware-Reset (RTS) sind alle Einstellungen unverändert: Frequenz, Verstärkung, K, Bandbreite, Alarm, Mindestbreite, Display, Touch-Kalibrierung. Das Abziehen der Stromversorgung wurde nicht getestet.
- **A4 bestanden:** Zünder in 1 m, so schnell wie möglich geklickt.
  - Der Alarm kam 1,2 s nach dem ersten erkannten Funken (Gerätezeit), am Display etwa 2,3 s nach dem ersten Klick. Gefordert sind < 5 s.
  - Spitzen 28–42 dB; etwa jeder zweite Klick erfasst (Abstand ~0,46 s).
- **A5c bestanden:** WLAN-Last am Notebook (YouTube, 1 min), 0 Ereignisse, durchgehend ruhig.
- **A5a/A5b nicht bestanden:** Handy in 10–20 cm, Telefonat bzw. Video.
  - Im Dauerbetrieb ist es ruhig. Beim **Verbindungsaufbau** (Anruf, Videostart, kurz nach Videoende) kommt aber je ein Ausbruch von 0,2–0,9 s: 7–13 Ereignisse, 24–33 dB, bis 193 Impulse je Schnappschuss, Breite 4–40, nicht übersteuert. Folge: je 10 s Alarm.
  - Funk-Zähler 0: Das Handy sendet nicht im Empfangsfenster. Vermutlich übersteuert seine Sendeleistung in 20 cm die Eingangsstufe, und es entsteht ein breitbandiger Impulsregen.
  - Nach Impulszahl, Breite und Spitze nicht vom Zünder zu trennen. Der Zünder liefert ebenfalls bis 112 Impulse je Schnappschuss, weil er in viele Teilentladungen zerfällt.
  - Möglicher Unterschied: Während der Handy-Ausbrüche ist das örtliche Rauschen angehoben (34–58 ‰ erhöhte Schnappschüsse, 17–48 Unklar). Beim Zünder: 2 ‰, 1 Unklar. Als Ausschlussregel noch nicht eingebaut, weil ein Lichtbogen ähnlich aussehen könnte.
  - Nächster Schritt: Telefonat in 1 m und 3 m. Bleibt es ab 1 m ruhig, genügt die Betriebsregel „Handy ≥ 1 m vom Melder“.

### Abnahme A7 (1 h, 20:40–21:41)
- **Bestanden:** 3660 von 3660 Sekundenzeilen, keine Lücke über 1,5 s, Gerätezeit monoton (Abstand 0,98–1,02 s), Rechnerzeit monoton, 0 verworfen, 0 Aufnahmefehler. Zeitabdeckung 13,5–16,1 %, im Mittel 15,6 %.
- Nach den Tests als zweiter Ruhetest: 51 min, davon 3017 s ruhig, 159 Nadeln aussortiert.
- Einzige Ausnahme: 21:24:08–21:24:48 kamen 14 Ereignisse (24–32 dB, bis 82 Impulse je Schnappschuss) mit 2 × 10 s Alarm. Bestätigt: **Handy in der Nähe** (Hintergrundverkehr, ohne aktives Telefonieren). Die Handy-Ausbrüche kommen also auch unaufgefordert.

### MacBook (M5 Pro) als Störer
- In 10–15 cm neben dem CYD: Dauer-Alarm, etwa 1 Ereignis/s (26–30 dB, Breite 4–24, 2–54 Impulse je Schnappschuss), dazu 200–360 Nadeln je 20 s.
  - Das Rauschen ist **nicht** angehoben (6 ‰), Unklar praktisch 0. Es ist also keine Übersteuerung, sondern echte breitbandige Impulsabstrahlung bei 2,3 GHz (Schaltregler, USB-C/TB, Display-Takt).
  - Nicht von Funken zu unterscheiden.
- In 1 m: 40 s lang 0 Ereignisse, 0 Nadeln, ruhig.
- Wichtig für den Einsatz: Am Einsatzort steht ein Notebook, das die serielle Ausgabe mitschreibt. Deshalb das CYD nicht direkt neben das Notebook legen (langes USB-Kabel oder Powerbank + SD).

## 19.12.2026: Bildschirmfotos, Powerbank

### Bildschirmfoto `M SHOT`
- Liest den Display-RAM zeilenweise über RAMRD (0x2E) bei 4 MHz zurück und sendet ihn als Base64. Am Rechner macht `tools/cyd_screenshot.py` ein PNG daraus. Ein Bild dauert ≈ 30 s, so lange pausiert die Erkennung.
- Der ST7789 schickt vor den Pixeln **ein Dummy-Byte**, danach RGB666 mit 3 Byte je Pixel. Die Suche nach den unteren 2 Bit findet die Verschiebung nur bis auf ganze Bytes. Mit 0 statt 8 Bit sind die Farben rotiert (grüner Kopf wird blau). Fest eingestellt: 8 Bit.
- Die Bilder in `docs/img/` sind während Zünder-Klicks aufgenommen (Alarm, 84,6/s). Auf der Spektrumseite heben die Funken das gemittelte Spektrum kaum an, weil sie zu kurz sind.

### Zünder nahe am USB-Kabel: CH340 hängt
- Bei Zünder-Klicks in der Nähe hing zweimal die USB-Seriell-Brücke (CH340). Windows meldet dann „Gerät funktioniert nicht“, der Port lässt sich nicht mehr öffnen. Das ESP32 lief weiter, die Rate auf dem Display wurde weiter angezeigt.
- Erst Ab- und Anstecken half (startet auch das ESP32 neu). Am Einsatzort: USB-Kabel nicht dicht an der Funkenstrecke führen, Ferrit/kurzes Kabel. Bei Ausfall des Mitschriebs bleibt die SD als Rückfall.

### Powerbank (ohne SD)
- Zähler sind beim Umstecken verloren gegangen. Danach stand das Gerät auf 2200 MHz / Verstärkung 42, vermutlich über die Tasten der Spektrumseite verstellt. Zurückgesetzt auf 2300 / 46.

### Offen
- Abstandstest Handy und MacBook (z. B. 0,3 / 0,6 / 1 / 2 / 3 m), auch MacBook unter Last bzw. beim Laden. Er entscheidet zwischen einer Betriebsregel (Mindestabstand) und einer geänderten Alarmlogik. A3 nach dem Wechsel auf Mindestbreite 4 nicht wiederholt (keine Verschlechterung zu erwarten).
- Herkunft des 1,29-s-Takts klären (z. B. ob er mit der PHY-Kalibrierung des Wi-Fi-Treibers zusammenfällt; nach dem Takt ausblenden statt nach der Breite wäre eine Alternative).
- Test an der Zielanlage (Normalbetrieb gegen Hochspannungsanlauf).
- Betrieb an der Powerbank mit microSD (SD-Pfad ungetestet; dabei prüfen, ob der Kleinimpuls-Teppich vom Notebook kommt).
- Die Spektrumseite ist bislang nur als Bildschirmfoto geprüft, noch nicht am Gerät bedient.
- Möglicher Ausbau: Spektralflachheit als zweites Kriterium (OFDM-Spitzen sind ~20 MHz breit, ein Impuls füllt die ganzen 67 MHz).
- Die CSV verliert bei über ~300 Ereignissen/s Zeilen (115200 Bd); die Zahl steht in der Statuszeile („verworfen“).
