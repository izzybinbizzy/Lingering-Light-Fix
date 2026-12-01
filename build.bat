@echo off
rem Builds the plugin and runs its off-game tests, then the debugging logger in logger\. Needs git, xmake 3 and the Visual Studio C++ tools.
cd /d "%~dp0"
if not exist "lib\commonlibsse-ng" git clone https://github.com/alandtse/CommonLibVR "lib\commonlibsse-ng" || exit /b 1
git -C "lib\commonlibsse-ng" checkout d13d10a0ccb4945870eb841bf1ad8a6cf5ed84dd || exit /b 1
xmake f -y -m releasedbg || exit /b 1
xmake -y || exit /b 1
xmake build -y testfloor || exit /b 1
build\windows\x64\releasedbg\testfloor.exe || exit /b 1
rem the logger is its own xmake project (-P . keeps xmake on it, not on the configured project above); it builds on the same CommonLib checkout, linked into its lib folder
if not exist "logger\lib" mkdir "logger\lib"
if not exist "logger\lib\commonlibsse-ng" mklink /J "logger\lib\commonlibsse-ng" "%~dp0lib\commonlibsse-ng" || exit /b 1
pushd logger
xmake f -P . -y -m releasedbg || (popd & exit /b 1)
xmake -P . -y || (popd & exit /b 1)
popd
dir /s /b build\*.dll logger\build\*.dll
