# PixelCapture

A native screen recorder for Windows 10 and 11 that puts sharp text and even frame pacing first. Everything is captured, encoded and stored on your own computer: no account, no cloud, no telemetry.

![PixelCapture recorder page](docs/images/recorder.png)

## What it does

- Records a display, a single window or a region at the original pixel resolution. 720p, 1080p, 1440p, 4K and custom sizes are optional.
- Records at 24 to 240 FPS. The default follows your display, for example 100 FPS at 100 Hz, and samples the screen in step with it so that no picture is repeated or missed.
- Encodes H.264, HEVC and AV1 on the graphics card (NVENC, AMF, Quick Sync) or the CPU, with 4:2:0, 4:4:4 or RGB color.
- Offers a True Lossless mode that is bit-exact.
- Records system sound and microphone with separate volumes, meters, mute, noise reduction, and mixed or separate tracks.
- Pauses and resumes, counts down, takes screenshots, and stops after a set time. A floating toolbar, a tray icon and global shortcuts control it.
- Shows the pointer, a highlight and click marks if you want them.
- Always writes a crash-safe MKV first, then converts it to MP4 or MOV without re-encoding. After a crash or power cut it offers to repair the unfinished file.

## Install

Run `PixelCapture-1.3.3-setup.exe`. It does not need administrator rights and brings everything it needs. The installer is not code-signed, so Windows SmartScreen may show a warning.

Requirements: Windows 10 version 1903 or newer, 64-bit, and a graphics card with Direct3D 11.

## Default shortcuts

| Action | Keys |
| --- | --- |
| Start or stop recording | Ctrl+Shift+F9 |
| Pause or resume | Ctrl+Shift+F10 |
| Take screenshot | Ctrl+Shift+F11 |
| Mute or unmute microphone | Ctrl+Shift+F12 |

They work while other programs are in front, and that program keeps the focus, so a full-screen game stays open. The floating toolbar and warnings wait until you leave the game. After a recording PixelCapture stays minimised, unless you turn on **Show the recording when it is finished**. You can change the shortcuts in Settings.

## Sound

System sound is recorded from the start. The microphone is off until you turn it on: click the microphone icon next to the level bars, or use the switch under Audio. The bars move when a source is heard, so you can check both before you record.

Each source has its own volume slider next to its icon, from 0 to 200 %. Click the icon to mute it. Both work before and during a recording. On the floating toolbar, the sliders button opens the same controls.

Noise reduction (under Audio, Microphone) measures the steady background noise of your microphone, such as hiss, hum or a fan, and removes it. It uses no AI, so other voices, music and keyboard clicks stay audible.

If a recording is silent, PixelCapture says why, for example because sound was playing on a different output than the one being recorded.

## Choosing a quality

| Quality | H.264 on the graphics card | Use it for |
| --- | --- | --- |
| Standard | CQP 24 | Long recordings, small files |
| High | CQP 19 | Everyday use, smaller files |
| Ultra (default) | CQP 15 | Sharp text and fine detail |
| Visually lossless | CQP 11 | Near-original pictures |
| True lossless | RGB, CPU only | Exact pixels, very large files |

The **Recommended** preset is the default: original size, the frame rate of your display, Ultra quality, and H.264 in an MP4 file. The rate stays within H.264 level 5.2, which current computers and phones play. For fast displays that means an even share, for example 120 FPS at 240 Hz.

For YouTube and other sites choose **For sharing**. It records 60 FPS, the most that these sites usually keep. If an older phone or TV cannot play a 100 or 120 FPS video, this preset helps as well.

Keep the resolution at **Native** for sharp text. A larger size adds no detail, and a smaller one removes some. In a video player, a video looks sharpest at 100 % size or full screen.

For small colored text, choose the **Code and text** preset. It keeps full color detail (4:4:4), which most players support but many browsers and phones do not.

## Known limits

- While you record, PixelCapture's own window is black in screenshots made by other programs. Turn off **Hide PixelCapture from recordings** in Settings to change that.
- Protected content (DRM video, windows that block capture) stays black. PixelCapture does not work around this.
- Windows draws nothing for a minimised window. PixelCapture opens the window, behind its own, when you choose or record it.
- On Windows 10, window recording uses Windows Graphics Capture, which draws a yellow border around the window and delivers at most about 60 new pictures per second. Display and region recording have neither limit.
- A recording cannot contain more distinct pictures than the display shows. At 100 Hz, a 120 FPS file repeats some pictures, and PixelCapture tells you when recording begins.
- HDR displays are converted to SDR with a notice. HDR files are not written.
- Quality, speed and memory were measured on one computer with an AMD graphics unit. See [the test results](docs/TEST_RESULTS.md) for what was and was not tested.

## Documentation

- [Building and packaging](docs/BUILDING.md)
- [How it works](docs/ARCHITECTURE.md)
- [Test results](docs/TEST_RESULTS.md)

## License

GPL-3.0-or-later, see [LICENSE](LICENSE). The bundled libraries are listed in [THIRD_PARTY.md](THIRD_PARTY.md).
