# Test results

Measured on 24 December 2026 with version 1.0.0, release build.

**Computer:** Ryzen 5 5600G with its built-in Radeon graphics, 14 GB of usable memory, Windows 10 Pro 22H2, one 1920 × 1080 display at 100 Hz and 100 % scaling. This is an entry-level graphics unit, so a dedicated card should have more headroom.

To repeat the tests, run `scripts\build.ps1 -Test` and `scripts\live-tests.ps1`.

## Summary

| Goal | Result |
| --- | --- |
| Idle memory below 100 MB | 70 MB with live preview, 29 MB without |
| 150 to 300 MB while recording 1080p on the graphics card | 110 MB with preview in the application, 102 to 110 MB in the pacing test |
| Stable 120 FPS | 10 minutes, 72,007 frames, 0 dropped |
| Low CPU use | 0.9 % of the whole processor at 1080p120 |
| No memory growth | Recorder process flat at about 52 MB, see below |

Memory is the private memory of the process, which is stricter than the working set shown by default in Task Manager.

## Automated tests

35 unit tests pass in the release and debug builds. They cover the clock and pauses, audio gaps and drift, noise reduction, encoder options, color conversion, scaling, rotated displays, HDR mapping, pointer shapes, the recommended frame rate, sampling in step with the display, lossless encoding, conversion between containers, recovery of a truncated file, file naming and file verification.

## Capture accuracy

The test shows a pattern with small text, one-pixel lines, gradients and color patches, records it losslessly and compares every pixel with the original.

| Source | Method | Result |
| --- | --- | --- |
| Region | Desktop Duplication | Identical |
| Region | Windows Graphics Capture | Identical |
| Window | Windows Graphics Capture | Identical |

## Picture quality

Recorded at 1280 × 720 and 60 FPS, then decoded and compared. Higher dB is better. Above 40 dB, differences are hard to see; above 50 dB they are practically invisible.

| Quality | Encoder | Color | Brightness detail | All colors |
| --- | --- | --- | --- | --- |
| Standard | H.264 AMF | 4:2:0 | 39.5 dB | 25.7 dB |
| High | H.264 AMF | 4:2:0 | 44.7 dB | 26.0 dB |
| Ultra | H.264 AMF | 4:2:0 | 48.2 dB | 26.0 dB |
| Visually lossless | H.264 AMF | 4:2:0 | 52.2 dB | 26.1 dB |
| Standard | HEVC AMF | 4:2:0 | 41.2 dB | 25.7 dB |
| High | HEVC AMF | 4:2:0 | 45.2 dB | 25.9 dB |
| Ultra | HEVC AMF | 4:2:0 | 48.3 dB | 26.0 dB |
| Visually lossless | HEVC AMF | 4:2:0 | 51.5 dB | 26.1 dB |
| High | H.264 CPU | 4:2:0 | 45.1 dB | 26.0 dB |
| High | AV1 CPU | 4:2:0 | 52.3 dB | 26.1 dB |
| High | H.264 CPU | 4:4:4 | 44.9 dB | 43.4 dB |
| Visually lossless | H.264 CPU | 4:4:4 | 52.2 dB | 49.0 dB |
| High | HEVC CPU | 4:4:4 | 41.7 dB | 41.6 dB |
| True lossless | H.264, HEVC, FFV1 on the CPU | RGB | Identical | Identical |

The low "all colors" values for 4:2:0 come from the format, which stores color at half resolution. The pattern is a hard case: saturated colored text and one-pixel color edges. Choose 4:4:4 or the Code and text preset when that matters.

Flat color patches differ by at most 1 of 255 steps with H.264, 2 with AV1 and 3 with HEVC at Standard.

## Frame pacing

Full 1920 × 1080 recording of an animation that numbers its pictures. The display refreshes 100 times per second, which limits the number of distinct pictures.

| Setting | Frames | Distinct pictures per second | Dropped | CPU | GPU | Memory |
| --- | --- | --- | --- | --- | --- | --- |
| 30 FPS | 121 | 29.7 | 0 | 0.4 % | 21 % | 102 MB |
| 60 FPS | 241 | 60.1 | 0 | 0.6 % | 41 % | 105 MB |
| 120 FPS | 481 | 99.6 | 0 | 0.8 % | 50 % | 102 MB |
| 144 FPS | 578 | 99.5 | 0 | 0.8 % | 42 % | 108 MB |
| 240 FPS | 960 | 99.7 | 0 | 0.9 % | 68 % | 110 MB |

CPU is the share of the whole processor. GPU is the busiest engine used by PixelCapture, at whatever clock speed Windows had chosen.

### At the rate of the display (version 1.3.0)

The Recommended preset now records at the rate of the display. Up to 1.2.3, such a recording depended on luck: if it happened to sample the screen just when Windows updated it, some pictures were repeated and the next ones missed. Version 1.3.0 measures how long each picture has been on the screen and keeps its samples in the middle between two updates.

| 1080p at 100 FPS on the 100 Hz display, 4 s each | Distinct pictures per second |
| --- | --- |
| Before, 7 recordings | 84.6 to 100.0 |
| 1.3.0, 8 recordings | 98.2 to 99.2 |

The test animation itself showed about 95 to 96 new pictures per second when it started. In a simulation with clocks that drift apart, at most 1 step in 18 seconds was uneven, compared with up to 249 without the correction. One minute at 100 FPS (480 × 270) ran without dropped frames and at a steady 89 MB, including the test pattern. The recorded picture was on average 8 ms late against the display clock at 60 FPS.

## Endurance

Ten minutes of 1920 × 1080 at 120 FPS with system sound, while a compiler ran for part of the time: 72,007 frames, 0 dropped, 0.9 % CPU, 35 % GPU.

Memory in that process rose from 82.8 to 86.4 MB. The process also draws the test pattern, so the recorder was measured on its own as well: with the pattern in another process it stayed between 51.4 and 51.7 MB during 100 seconds at 120 FPS, and between 51.7 and 52.0 MB during 80 seconds at 240 FPS. Recordings of several hours were not tested.

## Picture and sound

A flash and a beep every second, recorded with a pause in the middle and compared with the display and sound card clocks:

| Stream | Average offset | Range |
| --- | --- | --- |
| Picture | +1.1 ms | -4.6 to +6.0 ms |
| Sound | +0.3 ms | -2.2 to +1.8 ms |

The pause did not shift either stream.

## Output formats

Short recordings checked with FFprobe. Resolution, frame rate, codec and duration matched the settings in all of them.

| Setting | File | Dropped |
| --- | --- | --- |
| 3840 × 2160, 60 FPS, HEVC AMF | MP4, AAC | 0, but 17 of 181 pictures were repeated |
| 2560 × 1440, 60 FPS, H.264 AMF | MOV, AAC | 0, 3 repeated |
| 1280 × 720, 24 FPS, H.264 AMF | MP4, FLAC | 0 |
| 1920 × 1080, 60 FPS, H.264 CPU | MKV | 0; 4 % CPU, 519 MB memory |
| 1920 × 1080, 60 FPS, H.264 lossless RGB | MKV | 0, 6 repeated; 5 % CPU, 531 MB memory |

1440p and 4K were scaled up from the 1080p display. Since version 1.0.3, enlarging to exactly two or three times the size repeats pixels instead of smoothing them, which a unit test checks pixel by pixel. The 4K result shows that this graphics unit is near its limit there.

## Reliability

- **Crash:** the application was killed while recording. At the next start it offered a repair, and the repaired MP4 contained all 5.0 seconds with sound.
- **Low disk space (simulated value):** one warning at 1000 MB, automatic stop at 150 MB, the file was intact, and a new recording was refused.
- **Microphone:** a recording with noise reduction and separate tracks had three valid tracks.
- **Silent sound sources (version 1.0.1):** sound on a second output was reported by name during the recording, a recording without any system sound said so when it was saved, and a recording with sound showed neither message.
- **Volume and mute (version 1.0.2):** changed during a recording while a tone played. The level in the file was 50 % at 50 %, 200 % at 200 %, 0 when muted, and back to 100 % afterwards.
- **Opening the finished recording (version 1.0.4):** after stopping, the window was back in front with the new recording selected in about 0.5 s (4 to 5 second recordings). It also opened from the tray, and stayed on the Recorder page with the option turned off.
- **Noise reduction (version 1.0.5):** the same microphone was recorded three times at the same moment with and without it. Steady room noise fell from about -37 dB to -63 dB and the filter took effect within half a second. The start-up phase was shortened afterwards; the final filter gave the same levels on two of these recordings. With synthetic speech added to that noise, pauses became about 21 dB quieter and the speech level changed by 0.4 dB. The filter used up to version 1.0.4 assumed a fixed noise level and achieved only 3 dB on this microphone. Voices, music and other changing sounds in the room are not noise to this filter and remain audible.
- **Toolbar in recordings (version 1.0.5):** up to version 1.0.4 the floating toolbar and warnings were recorded even with "Hide PixelCapture from recordings" turned on, because Windows 10 does not hide windows with per-pixel transparency. They are opaque now. A full-screen recording did not contain the toolbar, open or closed, while a second one with the option turned off did.
- **Interface:** start, pause, resume, stop, region selection, countdown, screenshot, rename, delete, verify, encoder test, tray and single instance were operated in the running application.

## Windows that were minimised or resized (version 1.1.1)

Up to version 1.1.0, choosing a minimised window gave a black preview, and a tiny picture (for example 146 × 20) once it was opened. Two related faults were found:

- The canvas of every window with a resize border included that invisible border, for example 700 × 500 for a 686 × 493 picture. The picture was enlarged by about 1 % to fit, which softened text. The earlier window test missed it because its window has no border.
- After a window was minimised and opened again, Windows reported wrong edges to the running capture.

`live_tests window` now uses an ordinary window with stripes one pixel wide. It opens a minimised window, resizes it, minimises it and opens it again, also in the middle of a recording. The preview had the exact size of the window each time, opening it did not take the focus, and all 400 stripes checked stayed sharp in the default and the lossless recording.

## Shortcuts in a full-screen game (version 1.3.2)

Up to version 1.3.0, starting a recording with a shortcut threw the user out of a full-screen game. A small Direct3D 11 program in exclusive full screen stood in for the game, and the shortcut was sent as key presses:

| Version | Full screen after the start |
| --- | --- |
| 1.3.0 | lost |
| 1.3.0, floating toolbar off | lost: minimising PixelCapture took the activation from the game |
| 1.3.0, minimising off | lost: the floating toolbar appeared on top of the game |
| 1.3.2 | kept, also after the stop |

Version 1.3.1 corrected the first cause only. Since 1.3.2 the toolbar, the region frame, the countdown and warnings stay hidden while a full-screen program is in front. When the test program was left during a recording, the toolbar appeared within 0.1 s, and going back to full screen worked with the toolbar open.

After a stop with a shortcut, PixelCapture stays minimised. Since version 1.3.3 it also does so after a click on Stop in the toolbar, unless **Show the recording when it is finished** is turned on. Actual games were not part of this test.

## Not tested

These parts are implemented, but this computer could not show that they work:

- NVIDIA NVENC, Intel Quick Sync and AV1 on the graphics card
- Several monitors, mixed scaling, rotated monitors and HDR displays (rotation and HDR color math are covered by unit tests only)
- Windows 11
- Native 1440p and 4K capture
- Recordings longer than ten minutes
