# RiseTombRaiderVR

An OpenXR VR mod for **Rise of the Tomb Raider (2015)**. Uses the game's native same-frame stereoscopic renderer, with a third-person camera and headset look-around.

**[Download the latest prerelease](https://github.com/farmerarmor/RiseTombRaiderVR/releases/tag/v0.1.0)**

## Requirements

- Windows x64 and an active PC OpenXR runtime.
- Steam game build **9575745**, DirectX 12, and Stereoscopic 3D enabled.
- Supported `ROTTR.exe` SHA-256: `4daad0e31a0b64bf5cc079881ba254c5f5392ce506444a7f8b38c28076437c7f`.
- Connect the headset and start its PC VR runtime before launching the game.
- Disable **Exclusive Fullscreen** and **Tessellation**.

Other executable builds are unsupported. DX11 transport remains in the source, but DX12 is the tested rendering path for this release.

## Install

1. Download and extract `RiseTombRaiderVR-v0.1.0.zip` to a temporary folder.
2. Close the game and its VR host. Open PowerShell in the extracted folder.
3. Run the installer, replacing the placeholder with the folder containing `ROTTR.exe`:

   ```powershell
   powershell -ExecutionPolicy Bypass -File .\install.ps1 -GamePath "<folder containing ROTTR.exe>"
   ```

The installer checks the executable, preserves an existing INI, and backs up overwritten files. It installs `d3d11.dll`, `atidxx64.dll`, `atiadlxx.dll`, `RiseTombRaiderVR.ini`, and `RiseTombRaiderVR/RiseTombRaiderVRHost.exe`. Install all DLLs and the host together.

To restore the state before the latest installation, close the game/host and run `uninstall.ps1` with the same `-GamePath`. The script refuses to overwrite files changed since installation.

In the game launcher enable **DirectX 12** and **Stereoscopic 3D**, disable **Exclusive Fullscreen** and **Tessellation**, then load a game. Gameplay enters full VR automatically. Menus use the stereo screen and return to VR when closed.

## Controls and settings

| Control | Action |
| --- | --- |
| F6 | Switch full VR / virtual stereo screen |
| F7 | Compare camera-history correction on/off |
| F8 | Compare depth reconstruction on/off; leave On for normal play |
| F9 | Recenter headset |

F7/F8 show a brief status label; they do not capture or trace. Normal mouse/controller camera orbit remains available.

Edit `RiseTombRaiderVR.ini` under `[VR]` and restart:

| Setting | Default | Effect |
| --- | --- | --- |
| AutoSwitchVR | 1 | Automatically use the stereo screen for menus and VR for gameplay. Set 0 for manual F6 switching. |
| HeadAim | 0 | 0 keeps native mouse/stick aim and weapon-aligned reticles. 1 lets the headset steer native bow/gun firing direction and reticle while aiming. |
| HUDScale | 1.0 | Smaller values shrink the HUD. |
| WorldScale | 100 | Larger values make the world appear smaller. |
| StartInVR | 0 | Initial view before automatic switching. |
| CorrectDepthRays | 1 | Correct per-eye depth/lighting reconstruction. |
| CorrectTiledLighting | 1 | Correct DX12 fire/local-light volumes. |
| UseRenderedCameraHistory | 1 | Supply actual previous rendered eye cameras to DX12 motion vectors. |

Manual F6 changes last until the next menu/gameplay transition. Head aiming retains normal mouse/stick input. VR motion-controller weapon tracking and first-person mode are not implemented.

The mod queries the headset's recommended per-eye resolution and refresh rate at launch. Those dimensions are the game output target; DLSS quality controls its input resolution. The game retains its selected desktop dimensions if the headset query fails. Restart after changing headset resolution/refresh settings.

## Known issues

- **Tessellation:** native stereo can turn parts of Lara's face/clothing black. Disable tessellation.
- **DLSS:** ghosting around objects can be more visible in full VR than on the virtual screen. The F7 comparison did not eliminate it.
- Automatic cutscene switching is not implemented; use F6 when desired.
- Runtime/headset combinations beyond the development setup need community testing.

The renderer preserves native per-eye output, independent DLSS histories on the real GPU, and corrected fire/local-light bounds. It does not use alternating-eye rendering or synthesize a second eye. This is an initial community prerelease.

## Build from source

Use Visual Studio 2022 C++ tools, the Windows SDK, CMake 3.24+, and Git. From a developer terminal:

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release
```

CMake fetches pinned OpenXR SDK and MinHook revisions. Runtime binaries are written under `build/bin/Release` for Visual Studio. To use the source-tree installer, create `dist` with the three DLLs, the default INI, and the host under `dist/RiseTombRaiderVR`.

The release uses the exact installed development DLL/host hashes, with payload checksums included. Native camera/aim/depth/lighting and DLSS ABI/math checks passed during development; the author accepted the current build for community release. Diagnostics, private captures/research and game files are not distributed.

## License and credits

LGPL 2.1. Based on [effcol/wiz3D](https://github.com/effcol/wiz3D) and the [TombRaiderVR](https://github.com/farmerarmor/TombRaiderVR) native-stereo bridge. See `LICENSE`, `THIRD_PARTY_NOTICES.md`, and `licenses/` for upstream attribution and dependency licenses.
