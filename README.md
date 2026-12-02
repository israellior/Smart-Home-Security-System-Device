<div align="center">

# 🔔 Porchlight — Doorbell Device

**The software inside the Porchlight doorbell: an event-driven C++ daemon, on-device vision, and a custom Linux image for the Raspberry Pi 4.**

[![Live](https://img.shields.io/badge/live-porchl.stream-2ea44f?style=for-the-badge)](https://porchl.stream)
[![App & backend repo](https://img.shields.io/badge/app_%26_backend_repo-React%20·%20Node.js-339933?style=for-the-badge)](https://github.com/israellior/Smart-Home-Security-System)

![C++20](https://img.shields.io/badge/C++20-00599C?logo=cplusplus&logoColor=white)
![Python](https://img.shields.io/badge/Python-3776AB?logo=python&logoColor=white)
![CMake](https://img.shields.io/badge/CMake-064F8C?logo=cmake&logoColor=white)
![Raspberry Pi](https://img.shields.io/badge/Raspberry_Pi_4-A22846?logo=raspberrypi&logoColor=white)
![GStreamer](https://img.shields.io/badge/GStreamer-FF3131?logo=gstreamer&logoColor=white)
![TensorFlow Lite](https://img.shields.io/badge/TensorFlow_Lite-FF6F00?logo=tensorflow&logoColor=white)
![WebRTC](https://img.shields.io/badge/WebRTC%20·%20LiveKit-333333?logo=webrtc&logoColor=white)
![Buildroot](https://img.shields.io/badge/Buildroot-Linux-FCC624?logo=linux&logoColor=black)

</div>

<!-- PHOTO: a photo of the physical doorbell (Pi + camera + HAT) works great here
<p align="center"><img src="docs/images/device.jpg" width="60%" alt="The Porchlight doorbell" /></p>
-->

## What it does

A button press chimes at once. A press, or a person at the door, records a 15 s clip and alerts the server within seconds — and when someone opens the app, the doorbell streams live video and two-way audio.

- 🔔 **Ring and motion alerts** that survive network outages
- 📹 **Live calls**: 30 fps video, the microphone through WebRTC's echo canceller, and the viewer's voice out of the speaker
- 🎞️ **Clip recording** (H.264 + AAC MP4) and direct upload to cloud storage
- 🧍 **Person detection** with TensorFlow Lite — the motion sensor only wakes the camera; the model decides whether to alert
- 🙂 **Face recognition on the device** — knows the household and rings by name
- 📶 **Phone-based setup**: the doorbell raises its own access point to receive Wi-Fi credentials
- 🔄 **A/B over-the-air updates**, signed and automatically rolled back if a new version fails to boot

**Hardware:** Raspberry Pi 4 · Camera Module 3 (wide) · WM8960 audio HAT (mic + speaker) · PIR motion sensor · push button · status LED

## Architecture

```mermaid
flowchart TB
    subgraph HW["Hardware"]
        BTN["Button · PIR"]
        CAM["Camera · Mic · Speaker"]
        LED["LED"]
    end

    subgraph D["porchlightd (C++20, single-threaded event loop)"]
        IO["I/O backends<br/>GPIO · chime · child processes"]
        CORE["Core<br/>pure decision logic<br/>no I/O"]
    end

    subgraph P["Child processes (Python)"]
        BRIDGE["server-bridge<br/>MQTT · WebSocket"]
        REC["record-clip<br/>+ person detection"]
        UP["upload-clip"]
        CALL["webrtc-video<br/>live call"]
        FACES["faces<br/>detect · align · embed"]
    end

    BTN --> IO
    IO -- "events" --> CORE
    CORE -- "actions" --> IO
    IO --> LED
    IO -- "spawn & watch (pidfd)" --> BRIDGE & REC & UP & CALL
    CAM --> REC & CALL
    REC --> FACES
    BRIDGE <-- "MQTT: alerts, commands" --> IOT["AWS IoT Core"]
    IOT <-- "queue in · publish out" --> SRV["App server"]
    BRIDGE -.->|"WebSocket (fallback)"| SRV
    UP -- "HTTPS, pre-signed URL" --> S3[("Clip storage<br/>Amazon S3")]
    CALL -- "WebRTC" --> LK["LiveKit SFU"]
```

## Engineering highlights

- **A testable core.** The daemon is split into a *core* that makes every decision (chime, record, alert, call) and *backends* that only report events and carry out actions. The core performs no I/O at all — enforced by the build, since its test binary links only the core library — so the whole doorbell's behavior is unit-tested without a camera, a sound card, a network or a Pi. **130+ unit tests**, zero warnings under `-Wall -Wextra -Wpedantic` in Debug and Release, plus an AddressSanitizer + UBSan build.
- **Event-driven Linux systems programming.** One single-threaded reactor over `epoll`, with `timerfd` for timers, `pidfd` to watch child processes, `libgpiod` edge events for the button and PIR, and RAII file descriptors (`unique_fd`) throughout.
- **Alerts that don't get lost — or duplicated.** A bounded outbox (200 alerts, 24 h max age, exponential backoff 2 s → 60 s) holds alerts while offline without flooding the server on reconnect. Presses are de-duplicated on the device, and a press during a motion recording upgrades the same event rather than creating a second one.
- **Media pipelines that hold up on real hardware.** GStreamer recording at 640×360/30 fps, H.264 + AAC. Getting there meant debugging problems the tests could not see: a quarter of the audio samples were silently dropped until each branch into the muxer got its own `queue`, and the camera only used ~98° of the 120° lens until I patched libcamera's GStreamer element so it could ask for the full sensor mode.
- **On-device AI on a Pi.** Person detection with TensorFlow Lite on frames tapped from the recorder's pipeline. Face recognition runs BlazeFace detection, a similarity-transform alignment written in NumPy, and SFace embeddings converted from ONNX to TFLite; matching is a single dot product. Only face embeddings are stored on the device — no names, no photos.
- **A custom, reproducible OS image.** Built with Buildroot as an external tree: systemd, NetworkManager, the daemon as a service, and RAUC A/B slots with U-Boot, so a failed update boots back into the previous version. Every unit runs the same image, which holds no Wi-Fi password and no device credential; each device gets its identity on first boot.

## Repository layout

| Path | What |
|---|---|
| [`porchlightd/`](porchlightd) | The C++ daemon: [`src/core`](porchlightd/src/core) (logic), [`src/io`](porchlightd/src/io) (hardware & network), [`tests`](porchlightd/tests) — [daemon README](porchlightd/README.md) |
| [`pi/`](pi) | Python programs: server bridge, live call, recorder with person detection, uploader, faces, first boot, Wi-Fi setup, updater, systemd units |
| [`image/buildroot/`](image/buildroot) | The Raspberry Pi OS image and release tooling — [image README](image/buildroot/README.md) |
| [`docs/`](docs) | [Architecture as built](docs/architecture.md), the [server contract](docs/server-brief.md) |
| [`DESIGN.md`](DESIGN.md) | The target design and the decisions behind it |
| [`RUNBOOK.md`](RUNBOOK.md) | Starting the whole system from cold on the development setup |

## Building and testing the daemon

```bash
cd porchlightd
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/tests/core_tests
./build/tests/runtime_tests
```

The tests run on any Linux machine (including WSL2). The `porchlightd` binary itself is built only with `-DPORCHLIGHT_GPIO=ON`, which needs libgpiod 2.x — in practice, on the Pi. Building the full SD-card image is covered in the [image README](image/buildroot/README.md).

## How it was built

Designed and built by me with [Claude Code](https://claude.com/claude-code) as a pair programmer. [`CLAUDE.md`](CLAUDE.md) is the working context I maintain for it, and [`DESIGN.md`](DESIGN.md) records the decisions it works within.

---

<div align="center">
<b>Lior Israel</b> · <a href="https://www.linkedin.com/in/liorisrael1">LinkedIn</a> · <a href="https://github.com/israellior">GitHub</a>
</div>
