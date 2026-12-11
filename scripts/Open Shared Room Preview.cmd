@echo off
setlocal
cd /d "%~dp0.."
set "QT_QPA_PLATFORM=windows"
node signaling-worker\tests\run-native-service.mjs build\release\RoomUiWindowsTests.exe build\manual-room-preview windows-media shared-room-preview
if errorlevel 1 pause
