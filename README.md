# VideoCropper

VideoCropper is a small Windows app for trimming an MP4. Open a video, drag the timeline to choose what to keep, and save that range as a new file. The original is never overwritten.

## What you can do

- Open an MP4 from the **Open MP4** button, or drop one onto the window.
- Preview the video. Playback stays inside the kept range and stops at the end handle.
- Drag the left handle to crop the beginning and the right handle to crop the end. Click the bar to preview a frame.
- **Strip Audio** is a toggle. On mutes the preview and shows **No audio**. Off brings the audio back. Save Crop drops the audio only while the toggle is on.
- If the file already has no audio track, **No audio** stays on and the saved video is silent.
- **Save Crop** writes a new MP4. The suggested name is `name_cropped.mp4`, or `name_noaudio.mp4` when audio is stripped.
- **Exit** closes the window. **ABOUT** opens the version dialog.

Saving re-encodes the selected range, so a long video takes a while. The status line shows progress. While a save is running, **Play** becomes **Cancel**.

## Keyboard

| Key | Action |
| --- | --- |
| Space | Play or pause |
| Left / Right | Step 0.25 seconds |
| Shift+Left / Shift+Right | Step 1 second |
| `[` | Move the start handle to the playhead |
| `]` | Move the end handle to the playhead |

## Build

You need Visual Studio 2022 or newer with the **Desktop development with C++** workload, the MSVC v145 toolset, and the Windows 10/11 SDK. The project is x64 only and uses C++17.

Open `VideoCropper.sln`, choose **Release | x64**, and build. The executable is:

```text
bin\x64\Release\VideoCropper.exe
```

From a Developer Command Prompt:

```bat
msbuild VideoCropper.sln /p:Configuration=Release /p:Platform=x64
```

You can also pass an MP4 on the command line and it opens on launch:

```bat
VideoCropper.exe C:\Videos\clip.mp4
```

## Notes

Only MP4 files are supported. The preview uses Media Foundation and Direct3D 11. Save Crop encodes H.264 video and AAC audio for the kept range.

## Version

Version 0.1.1. 

## License

[MIT](./LICENSE) © 2026 MiraNova Studio.

