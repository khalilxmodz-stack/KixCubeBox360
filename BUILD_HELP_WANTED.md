# KixCube360 — volunteer XEX build request

**Target:** Xbox 360 RGH/JTAG  
**Project:** KixCube360, based on the HarissaCube source under GPL-2.0  
**Build configuration:** `Release | Xbox 360`

## We need

A volunteer who already has a Windows development environment with:

- Visual Studio 2010 and the Xbox 360 project integration.
- A legitimately licensed Xbox 360 XDK installation.
- The XDK `spac.exe` tool available under `%XEDK%\bin\win32\spac.exe`.

The maintainer currently works from an Android phone and does not have access to a Windows PC.

## Build from the current source

1. Clone this repository and use the latest `main` branch.
2. Open `platform/xbox360/harissacube.sln` in Visual Studio 2010.
3. Select `Release` and `Xbox 360`.
4. Build the solution.
5. Verify that the generated XEX is non-empty and starts on an RGH/JTAG console, if console testing is available.
6. Package `default.xex` together with the repository's `data/` directory.

Please include:
- The exact commit SHA that was built.
- The Visual Studio / XDK versions used.
- The build log (especially any warnings or errors).
- The XEX and runtime `data/` package, or a public download link.

## Important licensing and security rules

- Do not upload or redistribute the Xbox 360 XDK, SDK headers, import libraries, compiler binaries, or license files.
- Do not ask the maintainer for GitHub passwords, personal access tokens, or account access.
- A volunteer can build their own clone locally and publish only the resulting KixCube360 binary/package and build log.
- Please do not use random repacked SDK downloads. The build environment must be lawfully obtained.

## Linux/macOS toolchain alternative (experimental)

A volunteer may also investigate [OXDK](https://github.com/Horrible-Dev/OXDK), which can build Xbox 360 XEX2 targets with Clang on Linux/macOS without Visual Studio. It is **not** a replacement for Microsoft's XDK: it still requires the volunteer's own XDK files. KixCube360 currently has a Visual Studio solution, so an OXDK Makefile/build integration would need to be adapted and validated before it can replace the current build workflow. This path has not yet been tested with KixCube360.

## Why this needs a volunteer

The repository's GitHub Actions workflow is prepared for a Windows self-hosted runner carrying the `XBOX360-XDK` label. GitHub can route a job to a physical or virtual self-hosted runner, but the runner must already have the proprietary toolchain installed. A standard GitHub-hosted Windows runner does not supply the legacy Xbox 360 XDK.

The current GitHub Actions run may remain queued until such a runner connects. A volunteer can also build the latest source locally without being given write access to this repository.
