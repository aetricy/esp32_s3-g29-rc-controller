# Shared ESP32 Project Context

This repository contains two related but independently built PlatformIO / ESP-IDF projects:

- `ESP32_S3/` is the G29 transmitter. It handles USB host input from the Logitech G29 and sends control/configuration data over ESP-NOW. Main implementation areas include `src/main.c`, `lib/g29/`, `lib/esp_now/`, and `lib/features/`.
- `ESP32_C3/` is the vehicle receiver. It receives ESP-NOW data and drives vehicle outputs. Main implementation areas include `src/main.c`, `lib/esp_now_receive/`, `lib/pwm/`, `lib/indicator/`, and `lib/config/`.

## Working across both projects

- Treat the two directories as separate firmware projects. Check the relevant project's `platformio.ini` and build that project independently; do not mix their board or SDK configuration.
- When changing ESP-NOW packets, shared configuration, control ranges, or failsafe behavior, inspect and update both sender and receiver as needed. Keep packet layouts and assumptions compatible.
- Use the root `README.md` and `ESP32_RC_Drift_Roadmap.md` for system-level context, but verify current behavior against the source because documentation may lag behind implementation.
- Keep changes focused. Avoid editing generated build output under `.pio/` or vendored dependencies under `managed_components/` unless the task specifically requires it.
- Verify the affected project builds after firmware changes. Do not upload firmware to hardware unless asked.

## Conversation history

This file provides repository context; it does not contain or grant access to previous Claude, Copilot, or other chat conversations. Do not assume decisions that are not recorded in the repository or current conversation. If a prior-chat decision is needed, ask the user to provide it and record confirmed, durable project decisions in the relevant documentation.
