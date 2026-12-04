# CardSynth SD JSON (Phase 18): host-side unit tests for the REAL
# sd_files.cpp against a fake pattern store + in-memory SD card.
# Covers: named pattern round trip (v2 settings), v1 tolerance, song
# bundles (chain + deduped patterns -> slots), directory scan,
# malformed rejection, blank-name GUID fallback.
$ErrorActionPreference = 'Stop'
Set-Location (Split-Path -Parent $PSScriptRoot)

$out = 'build\sdjson_test.exe'
New-Item -ItemType Directory -Force -Path build | Out-Null
& g++ -std=c++17 -O1 -Wall `
  -I test\hoststub `
  -o $out test\sdjson_test.cpp firmware\cardsynth\sd_files.cpp
if ($LASTEXITCODE -ne 0) { throw 'sdjson host test build failed' }
& $out
if ($LASTEXITCODE -ne 0) { throw 'sdjson self-test failed' }
exit 0
