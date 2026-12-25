# GitHub Actions — Building KixCube360 for Xbox 360

The repository now contains `.github/workflows/build-xex.yml`. It builds the **Release | Xbox 360** solution, stages the XEX as `KixCube360/default.xex`, includes the runtime `data` directory and uploads both the loose files and a ZIP package as a workflow artifact.

## Why a self-hosted runner is required

This project is an Xbox 360 XDK project, not a normal Windows desktop executable. Its Visual Studio solution targets the `Xbox 360` platform and its project invokes the XDK `spac.exe` tool to generate the dashboard SPA. The required build environment is:

- Windows x64 machine.
- Visual Studio 2010 with the C++ workload and Xbox 360 project integration.
- A properly licensed Xbox 360 XDK installation (the project was documented against XDK 2.0.21076 or a close version).
- Machine environment variable `XEDK` pointing to the XDK root.
- Visual Studio 2010 environment script `vsvars32.bat` / `VS100COMNTOOLS`.

GitHub-hosted Windows runners do not provide this proprietary Xbox 360 toolchain. Do not copy the XDK, SDK libraries, compiler binaries or license files into this repository or workflow artifacts.

## Register the runner

1. On the Windows build machine, install the prerequisites above and confirm that `%XEDK%\bin\win32\spac.exe` exists.
2. Open the repository's **Settings → Actions → Runners** page and choose **New self-hosted runner → Windows → x64**.
3. Follow GitHub's displayed setup steps on the build machine. During runner configuration, assign the custom label `XBOX360-XDK` (retain the default `self-hosted`, `windows` and `x64` labels).
4. Run the runner as a service or keep its runner process active. Restart it after changing machine environment variables so it receives the new `XEDK` and Visual Studio settings.

The workflow deliberately listens only for pushes to `main` that touch build inputs and for manual `workflow_dispatch`. It does not run untrusted pull-request code on the self-hosted machine.

## Start a build

- Open **Actions → Build KixCube360 XEX → Run workflow** and choose `main`.
- Or push a change to `platform/xbox360/**`, `core/**`, `third_party/**`, `data/**` or `VERSION`.

The workflow checks for Visual Studio 2010, MSBuild 4.0, `XEDK` and `spac.exe`, then runs:

```bat
MSBuild.exe platform\xbox360\harissacube.sln /t:Rebuild /p:Configuration=Release "/p:Platform=Xbox 360" /m:1
```

A successful run uploads an artifact named `KixCube360-XEX-<run number>` containing:

- `default.xex` — ready to place in the console's KixCube360 folder.
- `data\` — runtime fonts and resources.
- `KixCube360-<version>.zip` — zipped package.
- `BUILD_INFO.txt` — source commit and build metadata.

## Troubleshooting

- **Job queued / waiting for a runner:** no online repository runner currently has all labels `self-hosted`, `windows`, `x64` and `XBOX360-XDK`.
- **XEDK is not defined:** set the machine-level `XEDK` environment variable and restart the runner service.
- **spac.exe not found:** check the XDK installation and `XEDK\bin\win32\spac.exe`.
- **Xbox 360 platform/toolset not found:** install the VS2010 Xbox 360 project integration and the XDK build components.
- **No .xex produced:** inspect the MSBuild output in the failed workflow job; packaging intentionally fails instead of publishing a fake or stale binary.

The workflow does not claim that a build succeeded until a non-empty `.xex` is found and uploaded.
