@echo off
rem Double-click entry point for the Ninebot dashboard launcher.
rem The launcher resolves every path from its own folder, so this package can
rem be moved or unzipped anywhere.  No installation is required.
start "" "%~dp0ninebot-qemu-launcher.exe"
