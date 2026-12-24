# Windows support

LabelStation makes a USB Brother PT-2430PC available over Wi-Fi.

## Build

The port monitor DLL is not tracked in git. Build it first, then build the
monitor application:

```bash
make -C windows/driver
dotnet build windows/app -c Release
```

Building the port monitor requires MinGW-w64 in `PATH` (install `mingw64-gcc`
on Fedora). Set `MINGW_CC=/path/to/x86_64-w64-mingw32-gcc` to use another
compiler. Building the monitor application targets .NET Framework 4.8 and
requires the .NET SDK 6 or newer; the reference assemblies are restored from
NuGet.

## Install

1. Install the official **Brother PT-2430PC** driver.
2. Switch the printer to USB mode `E`, not `EL`.
3. Run in an elevated PowerShell to add the printer with the port monitor:

```powershell
powershell -ExecutionPolicy Bypass -File .\windows\install.ps1 192.0.2.10
```

`-PortNumber 80` is the default. Rerun the script after rebuilding or changing
the LabelStation IP address.

### Printer status monitor

`windows\app\bin\Release\net48\labelstation_monitor.exe` is an optional tray
status monitor and settings manager. It uses the .NET Framework 4.8 that ships
with Windows 10 and 11.

## Notes

- Windows 10/11 x64 only.
- Disable Windows Protected Print Mode if enabled; it blocks third-party printer components.
- Built DLL/EXE are unsigned; for local use they can be loaded as-is or self-signed and trusted on the machine.
