# MP4Cropper

MP4Cropper is a small Windows app for trimming an MP4 or MOV. Open a video, drag the timeline to choose what to keep, and save that range as a new MP4. The original is never overwritten.

## What you can do

- Open an MP4 or MOV from the **Open Video** button, or drop one onto the window.
- Preview the video. Playback stays inside the kept range and stops at the end handle.
- Drag the left handle to crop the beginning and the right handle to crop the end. Click the bar to preview a frame.
- **Strip Audio** is a toggle. On mutes the preview and shows **No audio**. Off brings the audio back. Save Crop drops the audio only while the toggle is on.
- If the file already has no audio track, **No audio** stays on and the saved video is silent.
- **Save Crop** writes a new MP4. A MOV is saved as an MP4 too; the app does not write another MOV. The suggested name is `name_cropped.mp4`, or `name_noaudio.mp4` when audio is stripped.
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

Open `MP4Cropper.sln`, choose **Release | x64**, and build. The executable is:

```text
bin\x64\Release\MP4Cropper.exe
```

From a Developer Command Prompt:

```bat
msbuild MP4Cropper.sln /p:Configuration=Release /p:Platform=x64
```

You can also pass an MP4 or MOV on the command line and it opens on launch:

```bat
MP4Cropper.exe C:\Videos\clip.mp4
MP4Cropper.exe C:\Videos\clip.mov
```

## Installer

The setup program is built with [NSIS](https://nsis.sourceforge.io/) (Nullsoft Scriptable Install System). It packages the Release build together with the Visual C++ runtime libraries the app needs, then installs MP4Cropper for the current user. No administrator prompt is required.

1. Install [NSIS 3](https://nsis.sourceforge.io/Download).
2. Build **Release | x64** so `bin\x64\Release\MP4Cropper.exe` exists.
3. Run:

```bat
installer\build-installer.bat
```

The script copies `vcruntime140.dll`, `vcruntime140_1.dll`, and `msvcp140.dll` from your Visual Studio redistributable folder, then compiles `installer\MP4Cropper.nsi`.

The setup file is written to `bin\MP4Cropper-<version>-Setup.exe`. The version comes from `src\Version.h`.

Running the setup installs MP4Cropper to `%LOCALAPPDATA%\Programs\MP4Cropper`, adds a Start menu shortcut and a desktop shortcut, and lists it in Windows Settings under Apps. Windows Search finds it from that Start menu shortcut. Uninstall from Settings, or run `Uninstall.exe` in the install folder.

## Notes

Open an MP4 or a MOV that Windows Media Foundation can read, usually H.264 or HEVC with AAC. ProRes and other QuickTime-only codecs are not supported. Save Crop always writes an MP4, including when the source is a MOV. The saved file is H.264 video and AAC audio. Preview uses Media Foundation and Direct3D 11.

## Version

Version 0.1.3. 

## License

[MIT](./LICENSE) © 2026 MiraNova Studio.

