# Moonlight Client for Enigma2

This Enigma2 plugin is a [Moonlight](https://moonlight-stream.org/) client for low-latency cloud gaming. It streams games and your desktop from your PC to your TV using NVIDIA’s GameStream protocol.

<p>
  <a href="docs/hosts.webp"><img src="docs/hosts.webp" width="48%" alt="Moonlight PC list with streaming settings and pairing status"></a>
  <a href="docs/stream.webp"><img src="docs/stream.webp" width="48%" alt="Live H.265 stream with the Moonlight info bar and remote controls"></a>
</p>

## Installation

```sh
opkg install https://github.com/Haehnchen/enigma2-plugin-development/releases/latest/download/enigma2-plugin-extensions-moonlight.ipk
```

To install a local build, copy the IPK to the receiver and run `opkg install /path/to/package.ipk`. Restart the Enigma2 GUI, then open **Extensions → Moonlight**.

## Features

- H.264 and H.265 (HEVC) video with stereo audio.
- 720p or 1080p at 30 or 60 fps, with adjustable bitrate per PC.
- Automatic host discovery and PIN pairing.
- Game and desktop selection with the remote control.
- Input forwarding for one gamepad, with rumble and mouse mode.
- On-screen keyboard for sending text to the PC with the remote.
- Live stream statistics on the TV and the receiver’s front display.

## Connect

1. Start [Sunshine](https://github.com/LizardByte/Sunshine) or another Moonlight-compatible host on your PC. Connect the PC and receiver to the same trusted network.
2. Select the PC in Moonlight, press **Blue** and enter the displayed PIN in the host application.
3. Press **OK** to browse apps. Select a game or the desktop and press **OK** to start.

## Controls

- In the PC list, **Red** edits settings, **Green** adds a PC, **Yellow** searches and **Info** tests the gamepad.
- During playback, **OK** shows statistics, **Green** toggles mouse mode, **Blue** opens the on-screen keyboard and **Yellow** sends Enter.
- Press **Red** during playback to disconnect and leave the app running on the PC.
