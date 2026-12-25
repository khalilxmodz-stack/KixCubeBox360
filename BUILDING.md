# Building KixCube360 (Xbox 360 RGH/JTAG)

KixCube360 is built as an Xbox 360 executable (`.xex`).

## What you need

- Windows with **Visual Studio 2010** and the **Xbox 360 SDK** (XDK 2.0.21076 or close)
  installed, its Visual Studio integration included.

## Build

1. Open `platform/xbox360/harissacube.sln` in Visual Studio 2010.
2. Choose the **Release** configuration and the **Xbox 360** platform.
3. Build the solution. The result is `platform/xbox360/Release/harissacube.xex`.

From a command prompt, the same build:

```
MSBuild.exe platform\xbox360\harissacube.sln /p:Configuration=Release "/p:Platform=Xbox 360"
```

The version shown by the program comes from the `VERSION` file.

Rename `harissacube.xex` to `default.xex` and put it in the `KixCube360` folder on the console,
with the `data` folder next to it (see the README for the folder layout).

## GitHub Actions build

The repository includes an automated XEX workflow. Because the Xbox 360 XDK is proprietary, it
runs on a Windows self-hosted runner with Visual Studio 2010, the licensed XDK, `XEDK` set, and
the custom runner label `XBOX360-XDK`. See [GITHUB_ACTIONS_BUILD.md](GITHUB_ACTIONS_BUILD.md)
for runner setup, manual dispatch, artifact contents and troubleshooting.

## Interface texts

The menu texts of every language are in `platform/xbox360/lang/*.txt`; the program uses the
tables built from them in `platform/xbox360/xb_lang_table.h`.

## Third-party code

The libraries in `third_party/` (zlib, Zstandard, BearSSL) and the fonts (`third_party/inter`,
`third_party/noto-arabic`, `data/sys`) keep their own licenses: see `THIRD_PARTY_NOTICES.txt` and
the license files next to them.
