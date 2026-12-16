# Descriptor fixtures

Raw configuration descriptors (the bytes of
`UsbDeviceConnection.getRawDescriptors()`) captured from real interfaces:
`ams22-highspeed.bin` (Zoom AMS-22), `evo8-highspeed.bin` (Audient EVO 8) and
`polargo-highspeed.bin` (Blackstar Polar Go: 4 in, 2 out, plus a MIDI
function with its own AudioControl interface).
The parser tests in `uac_descriptors_tests.cpp` run against them, alongside
hand-built blobs for layouts neither device has (UAC1, per-altsetting rate
lists).
