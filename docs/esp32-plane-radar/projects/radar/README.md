# radar (starts as Waveshare's 4.3B LVGL v8 demo)

The ESP32 Plane Radar firmware. It begins as Waveshare's own LVGL v8 demo for
the ESP32-S3-Touch-LCD-4.3B, unchanged (see NOTICE.md), and grows ticket by
ticket (GJA-1010 onwards).

Open **this folder** in VS Code (File, Open Folder), then:

1. ESP-IDF **v5.5.2**, target **esp32s3**, port **COM5**, flash method **UART**.
2. `Ctrl+E` then `D`: build, flash and monitor. First build downloads LVGL and
   Waveshare's display components (a few minutes). Exit the monitor with `Ctrl+]`.

You should see LVGL's demo on the screen, responding to touch.
