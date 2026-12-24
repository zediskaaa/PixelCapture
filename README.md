# PixelCapture

A native screen recorder for Windows 10 and 11 that puts sharp text and even frame pacing first. Everything is captured, encoded and stored on your own computer: no account, no cloud, no telemetry.

![PixelCapture recorder page](docs/images/recorder.png)

## What it does

- Records a display, a single window, a region or only the webcam at the original pixel resolution. 720p, 1080p, 1440p, 4K and custom sizes are optional.
- Records at 24 to 240 FPS. 60 is the default, and the High performance preset uses 120.
- Encodes H.264, HEVC and AV1 on the graphics card (NVENC, AMF, Quick Sync) or the CPU, with 4:2:0, 4:4:4 or RGB color.
- Offers a True Lossless mode that is bit-exact.
- Records system sound and microphone with separate volumes, meters, mute, noise reduction, and mixed or separate tracks.
- Pauses and resumes, counts down, takes screenshots, and stops after a set time. A floating toolbar, a tray icon and global shortcuts control it.
- Works as a virtual camera: browsers and other programs can show your screen, a window, a region or the cleaned-up webcam wherever they accept a webcam.
- Shows the pointer, a highlight, click marks and a webcam picture if you want them.
- Always writes a crash-safe MKV first, then converts it to MP4 or MOV without re-encoding. After a crash or power cut it offers to repair the unfinished file.

## Install

Run `PixelCapture-1.2.2-setup.exe`. It does not need administrator rights and brings everything it needs. The installer is not code-signed, so Windows SmartScreen may show a warning.

Requirements: Windows 10 version 1903 or newer, 64-bit, and a graphics card with Direct3D 11.

## Default shortcuts

| Action | Keys |
| --- | --- |
| Start or stop recording | Ctrl+Shift+F9 |
| Pause or resume | Ctrl+Shift+F10 |
| Take screenshot | Ctrl+Shift+F11 |
| Mute or unmute microphone | Ctrl+Shift+F12 |

They work while other programs are in front. You can change them in Settings.

## Sound

System sound is recorded from the start. The microphone is off until you turn it on: click the microphone icon next to the level bars, or use the switch under Audio. The bars move when a source is heard, so you can check both before you record.

Each source has its own volume slider next to its icon, from 0 to 200 %. Click the icon to mute it. Both work before and during a recording. On the floating toolbar, the sliders button opens the same controls.

Noise reduction (under Audio, Microphone) measures the steady background noise of your microphone, such as hiss, hum or a fan, and removes it. It uses no AI, so other voices, music and keyboard clicks stay audible.

If a recording is silent, PixelCapture says why, for example because sound was playing on a different output than the one being recorded.

## Virtual camera

1. Choose a display, window, region or **Webcam**, as for a recording. With a screen source, add your webcam under **Pointer and webcam** if you want it in the picture.
2. Click the webcam button next to the screenshot button, or use the tray menu. A bar shows that the camera is on, and whether a program is using it.
3. In the browser or program, choose **PixelCapture Virtual Camera** as the camera. If it was open during the installation, restart it once.

The camera keeps running in the tray, and while you record or pause. It offers up to 1920 × 1080 at 30 or 60 FPS; other shapes get black bars. A camera carries no sound, so choose your microphone in the other program as usual. While the camera is off, programs see a dark picture that says so.

It works with programs that support DirectShow cameras, which includes Chromium-based browsers and OBS. The Windows Camera app and other Store apps do not list such cameras.

## Webcam

Choose **Webcam** above the preview to fill the whole picture with it, without anything behind. PixelCapture uses the clearest mode the camera offers, up to 1920 × 1080. Under **Pointer and webcam**, **Clarity** removes grain and makes edges crisper, and **Brightness** helps in a dark room. Both also work while recording. They are ordinary image processing on the graphics card, without AI. If the camera is unplugged, PixelCapture opens it again when it returns.

The webcam has its own frame rate, 30 FPS by default, because that is what cameras deliver. The screen keeps 60 FPS.

Some webcams start with an automatic exposure that stays much too dark, which also makes the picture soft and noisy. PixelCapture restarts the automatic exposure whenever it opens the camera, so the first picture appears about a second later. An exposure you set by hand in another program is not changed.

A lamp in front of you gives the clearest picture. If only the background is sharp and the lens has a ring around it, turn the ring slowly until your eyes are sharp.

## Choosing a quality

| Quality | H.264 on the graphics card | Use it for |
| --- | --- | --- |
| Standard | CQP 24 | Long recordings, small files |
| High | CQP 19 | Everyday use, smaller files |
| Ultra (default) | CQP 15 | Sharp text and fine detail |
| Visually lossless | CQP 11 | Near-original pictures |
| True lossless | RGB, CPU only | Exact pixels, very large files |

The **Recommended** preset is the default: original size, 60 FPS, Ultra quality, H.264 in an MP4 file, which plays on practically every device. Keep the resolution at **Native** for sharp text. A larger size adds no detail, and a smaller one removes some. In a video player, a video looks sharpest at 100 % size or full screen.

For small colored text, choose the **Code and text** preset. It keeps full color detail (4:4:4), which most players support but many browsers and phones do not.

## Known limits

- While you record or use the virtual camera, PixelCapture's own window is black in screenshots made by other programs. Turn off **Hide PixelCapture from recordings** in Settings to change that.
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
