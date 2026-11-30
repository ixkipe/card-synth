# CardSynth USB-MIDI input: host-side unit tests for the pure parts of the
# reader (MIDI byte parser + transport + tempo lock, USB-MIDI event packet
# expansion, endpoint pick policy). Same pattern as RG-808's --test-usbmidi.
$ErrorActionPreference = 'Stop'
Set-Location (Split-Path -Parent $PSScriptRoot)

$out = 'build\usbmidi_test.exe'
New-Item -ItemType Directory -Force -Path build | Out-Null
& g++ -std=c++17 -O1 -DCARDSYNTH_HOSTTEST -Wall `
  -o $out test\usbmidi_test.cpp firmware\cardsynth\usb_midi.cpp
if ($LASTEXITCODE -ne 0) { throw 'host test build failed' }
& $out
if ($LASTEXITCODE -ne 0) { throw 'usbmidi self-test failed' }
exit 0
