# hello (Lesson 01, GJA-1008)

First program for the Waveshare ESP32-S3-Touch-LCD-4.3B. Prints "Hello Gary!",
chip facts and a countdown to the monitor, then restarts. The screen stays dark.

Open **this folder** in VS Code (File, Open Folder), then:

1. ESP-IDF version **v5.5.2**, target **esp32s3**, port **COM5**, flash method **UART**.
2. `Ctrl+E` then `D`: build, flash and monitor. Exit the monitor with `Ctrl+]`.

Terminal equivalent: `idf.py -p COM5 build flash monitor`.
In a CoderFlow container: `get_idf && idf.py build` (no USB there, so no flash).
