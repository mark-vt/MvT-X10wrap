
# ----------------------- Deutsch / German ----- see English below ------------

* Zweck:
  - Exklusive Tastenbelegung der X10-Fernbedienung auf
    Tastaturtasten unter Linux

* Lizenz:
  - Absolut kostenlos für private Nutzer.
    Nutzung und Anpassung auf dem eigenen Rechner nach Belieben.
  - Verkauf oder kommerzielle Nutzung jeglicher Art nicht gestattet.
  - Copyright: Markus Herbert Lehmann, Nürnberg, Deutschland

* Gewährleistung:
  - Keine Gewährleistung, Garantie, Haftung oder Wartung,
  - Benutzung auf eigene Gefahr!
  - Copyrights, Alle Rechte bei Markus H. Lehmann, Nürnberg

* Änderungen durch Dritte:
  - Sie dürfen Versionen dieses Treibers in Ihrem eigenen Branch
    verbessern/erweitern/fehlerbeheben, jedoch nicht im main-Branch.
    Ich werde mir Ihre Änderungen gelegentlich ansehen und sie
    in den main-Branch aufnehmen, falls sie mir gefallen.

* Kompilieren:
  - gcc -Wall -Wno-unused-result -O2 "MHL-X10-wrapper.c" -o MHL-X10-wrapper

* Installieren:
  - sudo install -m 755 MHL-X10-wrapper /usr/local/bin/MHL-X10-wrapper
  - sudo cp 'MHL-X10-wrapper.service' /etc/systemd/system/

* Aktivieren:
  - sudo systemctl daemon-reload
  - sudo systemctl enable MHL-X10-wrapper
  - sudo systemctl start MHL-X10-wrapper

* Überprüfen:
  - systemctl status MHL-X10-wrapper
  - journalctl -u MHL-X10-wrapper -f

* Programmparameter:
    "Options:\n"
    "  -l              Enable debug logging\n"
    "  -d <usec>       Set debounce time (microseconds), 0=disable, default: %lu\n"
    "  -h, --help      Show this help\n"
    "  -v, --version   Show version\n"
    "  --device=PATH   Input device, default:'%s'\n"
    "  --no-grab       Do not grab input device (disables exclusive use)\n"

* We funktioniert das?:
  - Suche das richtige input device und öffne es exklusiv zum lesen.
    In meinem Falle:
    "/dev/input/by-id/usb-X10_Wireless_Technology_Inc_USB_Receiver-event-if00"
  - Erzeuge ein output devive:
    "MHL_X10_Wrapper"
  - Lese alle Events vom Input und schreibe ggf. gewünschte Übersetzung auf
    den Output oder starte ein anderes Programm wie z.B. "VLC" oder einen
    Dateimanager.

# -------------------------- English ------------------------------------------

* Purpose:
  - Exclusively maps the X10 remote control buttons to keyboard keys under Linux

* License:
  - Absolutely free for private users. Use and modification on your own computer are permitted.
  - Sale or commercial use of any kind is prohibited.
  - Copyrights: Markus Herbert Lehmann, Nuremberg, Germany

* Warranty:
  - No warranty, guarantee, or liability.
  - Use on your own risk!

* Modifications by Third Parties:
  - You may improve, extend, or fix bugs in versions of this driver in your
    own branch, but not in the main branch. I will occasionally review your
    modifications and, if I like them, add them in the main branch.

* Compile:
  - gcc -Wall -Wno-unused-result -O2 "MHL-X10-wrapper.c" -o MHL-X10-wrapper

* Install:
  - sudo install -m 755 MHL-X10-wrapper /usr/local/bin/MHL-X10-wrapper
  - sudo cp 'MHL-X10-wrapper.service' /etc/systemd/system/
  - sudo chmod 644 /etc/systemd/system/MHL-X10-wrapper.service

* Enable:
  - sudo systemctl daemon-reload
  - sudo systemctl enable MHL-X10-wrapper
  - sudo systemctl start MHL-X10-wrapper

* Verify:
- systemctl status MHL-X10-wrapper
- journalctl -u MHL-X10-wrapper -f

* Program parameters:
    "Options:\n"
    "  -l              Enable debug logging\n"
    "  -d <usec>       Set debounce time (microseconds), 0=disable, default: %lu\n"
    "  -h, --help      Show this help\n"
    "  -v, --version   Show version\n"
    "  --device=PATH   Input device, default:'%s'\n"
    "  --no-grab       Do not grab input device (disables exclusive use)\n"

* How does this work?:
  - Find the correct input device and open it exclusively for reading.
  In my case:
  "/dev/input/by-id/usb-X10_Wireless_Technology_Inc_USB_Receiver-event-if00"
  - Create an output device:
  "MHL_X10_Wrapper"
  - Read all events from the input and, if necessary, write the desired
    translation to the output or start another program such as "VLC" or
    a file manager.
