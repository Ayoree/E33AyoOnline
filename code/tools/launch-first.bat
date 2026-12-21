@echo off
rem Starts the first game instance (saves in Saved).
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0launch-one.ps1" %*
if errorlevel 1 pause
