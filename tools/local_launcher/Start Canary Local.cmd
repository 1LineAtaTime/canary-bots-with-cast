@echo off
REM Double-click to play: starts the Canary bot server stack (or uses the remote one when it
REM answers) and the game client. Close the game to stop everything. See README.md.
title Canary Local Launcher
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0Start-CanaryLocal.ps1" %*
