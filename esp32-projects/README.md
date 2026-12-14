# ESP32 projects

Gary's ESP32 builds. They live in this repo but are **not part of the chapter
website**: the site serves only `public/`, and this folder is left out of its
Docker image (`.dockerignore`, `.gcloudignore`), so `fly deploy` never ships it.

| Folder | What |
|---|---|
| [plane-radar/](plane-radar/) | The ESP32 Plane Radar: firmware 1.0 ([owner's guide](plane-radar/projects/radar/README.md)), desktop tools, and the 25 lessons it was built in |
| [container/](container/) | Installing ESP-IDF v5.5.2 in a CoderFlow task container, for any of these boards |

A new board or a fork (a smaller radar, say) gets its own folder here, next
to `plane-radar/`.

## Building

On the PC, open the firmware folder itself in VS Code (File, Open Folder),
for example `esp32-projects/plane-radar/projects/radar`. Use ESP-IDF
**v5.5.2**, target **esp32s3**, port **COM5**.

In a CoderFlow container, from the repo root:

```bash
bash esp32-projects/container/setup-esp-idf.sh     # once per task, about 5 minutes
source ~/.espressif/tools/activate_idf_v5.5.2.sh
cd esp32-projects/plane-radar/projects/radar && idf.py build
```

The container has no USB: build there, flash from the PC.
