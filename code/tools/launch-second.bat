@echo off
rem Starts the second game instance (saves in Saved_B, the window right of the first).
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0launch-one.ps1" -Second %*
if errorlevel 1 pause
