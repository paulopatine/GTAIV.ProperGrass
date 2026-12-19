@echo off
rem One-time setup for the automated tests: Windows Sandbox + nightly task (asks for administrator rights).
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0setup-test-machine.ps1"
