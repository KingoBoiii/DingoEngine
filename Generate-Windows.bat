@echo off
pushd %~dp0\
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\fetch-dingonet.ps1 || echo DingoNet fetch failed: premake leaves the networking module and Hearthvale out.
call vendor\premake\bin\premake5.exe vs2026
popd
PAUSE