# How it works

## Pipeline

```
 display ─ DXGI duplication ┐                       ┌ NV12 texture ─ NVENC / AMF ┐
                            ├ Compositor (D3D11) ───┤                            ├ Muxer ─ MKV ─ remux ─ MP4 / MOV
 window ── Graphics Capture ┘   crop, scale,        └ 3 staging textures ─ CPU,  │
                                pointer, clicks       Quick Sync                 │
 system sound ─ WASAPI ┐                                                         │
                       ├ AudioTimeline ─ gain, noise reduction, mix ─ encoder ───┘
 microphone ─── WASAPI ┘
```

| Thread | Work | Queue in front of it |
| --- | --- | --- |
| Capture | Waits for the next frame time, takes the newest picture, draws overlays, converts color | none |
| Video encoder | Feeds the encoder, reads packets | 3 to 8 frames |
| Audio | Reads both devices, mixes, encodes | device buffer |
| Muxer | Interleaves packets and writes to disk | bounded by bytes |
| Monitor | Measures CPU, GPU, memory, disk once per second | none |
| Interface | Qt only; never waits for any of the above | none |

All queues are bounded. If the encoder cannot keep up, the capture thread drops the new frame, counts it as dropped and raises a warning. Quality and frame rate are never lowered silently.

## Choosing the capture method

Automatic uses DXGI Desktop Duplication for displays and regions on Windows 10, because Windows Graphics Capture draws a border there that programs cannot hide. Windows are always captured through Windows Graphics Capture, the only method that records a covered window. On Windows 11 the border can be hidden, so Graphics Capture is used for everything. If duplication cannot be opened, Graphics Capture takes over.

## Timing

`SessionClock` turns the performance counter into recording time and leaves out pauses. Video frames sit on a fixed grid (frame n at n / fps), so files have a constant frame rate. When the screen did not change, the previous encoder surface is submitted again, which costs no copy.

When the frame rate equals the rate of the display or an even share of it, `SamplingPhase` shifts the moments of sampling into the middle between two display updates and follows the slow drift of the two clocks. The time stamps in the file stay on the grid.

Sound is placed by the device's own timestamps. Gaps, such as system sound going silent, are filled with silence. If a sound card runs slightly fast or slow, the resampler corrects it by a tiny amount. That is why sound and picture stay together in long recordings.

## Color

Conversion to BT.709 limited range happens in a shader with explicit rounding. Files are tagged with matrix, primaries, transfer and range. True Lossless stores RGB and skips the conversion. On an HDR display the scRGB picture is mapped so that SDR white stays exactly white; brighter highlights are clipped, and a notice is shown.

## Encoders

`makePlan` turns codec, encoder, quality and color into real encoder options, and the interface shows the resulting plan (for example `H.264 (AMD AMF) · 4:2:0 · CQP 19`). Which encoders work is found out by actually encoding a few frames in a separate process, so a faulty driver cannot take the application down. The result is cached until the graphics driver changes.

AMF and NVENC receive the Direct3D texture directly. Quick Sync and CPU encoders get the frame through system memory.

## Files

Recording always goes to MKV, which stays readable up to the last written cluster. A small journal file next to the settings notes every running recording. If PixelCapture finds a journal at startup whose recording did not finish, it offers to rebuild the file. MP4 and MOV are created by copying the packets afterwards; the MKV is deleted only after the new file has been checked. Existing files are never replaced.

A recording does not start with less than 500 MB of free space. It warns below 2 GB and stops itself below 200 MB while the file is still intact.

## Data on disk

`%LOCALAPPDATA%\PixelCapture` holds `settings.ini`, `history.json`, thumbnails, the encoder cache, journals and a log. Setting `PIXELCAPTURE_DATA_DIR` moves it, which the tests use.
