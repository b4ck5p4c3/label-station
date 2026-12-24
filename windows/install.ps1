#Requires -Version 5.1
#Requires -RunAsAdministrator
<#
.SYNOPSIS
Installs or updates the LabelStation port monitor and PT-2430PC queue.

.DESCRIPTION
Installs labelstation_portmon.dll (x64, user-mode) as a Windows print port
monitor, registers a PTLAN_* port pointing at the LabelStation HTTP API
(/peetouch/raw), and creates a Brother PT-2430PC queue on it with
bidirectional support enabled. Copies the tray monitor to Program Files,
configures its host/port and autostart, and launches it. Safe to rerun to
update the DLL, port, and tray monitor settings.

.PARAMETER PrinterHost
IPv4 address or DNS hostname of the LabelStation ESP32.

.PARAMETER QueueName
Windows printer queue name. Defaults to "Brother PT-2430PC".

.PARAMETER PortName
Port name. Defaults to PTLAN_<ip with underscores> (with _LS suffix if a
Standard TCP/IP port already uses that name).

.PARAMETER PortNumber
HTTP port on the ESP32. Defaults to 80.

.EXAMPLE
.\windows\install.ps1 192.0.2.10
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true, Position = 0)]
    [ValidateNotNullOrEmpty()]
    [Alias('PrinterIP')]
    [string]$PrinterHost,

    [Parameter(Position = 1)]
    [string]$QueueName = 'Brother PT-2430PC',

    [string]$PortName,

    [ValidateRange(1, 65535)]
    [int]$PortNumber = 80,

    [string]$DllPath
)

$ErrorActionPreference = 'Stop'
$script:MonitorName = 'LabelStation Raw TCP'
$script:MonitorDllName = 'labelstation_portmon.dll'
$script:MonitorRegPath = "HKLM:\SYSTEM\CurrentControlSet\Control\Print\Monitors\$($script:MonitorName)"
$script:PrinterAttributeEnableBidi = 0x0800
$script:TrayProcessName = 'labelstation_monitor'
$script:TrayExeName = 'labelstation_monitor.exe'
$script:TrayConfigName = 'labelstation_monitor.exe.config'
$script:TrayConfigRegPath = 'HKCU:\Software\LabelStation\Monitor'
$script:TrayRunRegPath = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
$script:TrayRunValueName = 'LabelStationMonitor'

if (-not ('LabelStationPortMonitorNative' -as [type])) {
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;

public static class LabelStationPortMonitorNative {
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    public struct MONITOR_INFO_2 {
        [MarshalAs(UnmanagedType.LPWStr)] public string pName;
        [MarshalAs(UnmanagedType.LPWStr)] public string pEnvironment;
        [MarshalAs(UnmanagedType.LPWStr)] public string pDLLName;
    }

    [DllImport("winspool.drv", EntryPoint = "AddMonitorW", CharSet = CharSet.Unicode, SetLastError = true)]
    public static extern bool AddMonitor(string pName, uint level, ref MONITOR_INFO_2 pMonitors);
}
'@
}

function Test-IsAdministrator {
    $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    $principal = New-Object Security.Principal.WindowsPrincipal($identity)
    return $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

function Resolve-PrinterIPv4 {
    param(
        [Parameter(Mandatory = $true)]
        [ValidateNotNullOrEmpty()]
        [string]$HostOrAddress
    )

    $parsed = $null
    if ([System.Net.IPAddress]::TryParse($HostOrAddress, [ref]$parsed)) {
        if ($parsed.AddressFamily -ne [System.Net.Sockets.AddressFamily]::InterNetwork) {
            throw "Printer address must be IPv4 or a hostname resolving to IPv4, got '$HostOrAddress'."
        }
        return $parsed.ToString()
    }

    try {
        $addresses = [System.Net.Dns]::GetHostAddresses($HostOrAddress)
    } catch {
        throw "Could not resolve printer host '$HostOrAddress': $($_.Exception.Message)"
    }

    $ipv4 = $addresses | Where-Object { $_.AddressFamily -eq [System.Net.Sockets.AddressFamily]::InterNetwork } | Select-Object -First 1
    if (-not $ipv4) {
        throw "Printer host '$HostOrAddress' did not resolve to an IPv4 address."
    }
    return $ipv4.ToString()
}

function Get-InstalledPt243Driver {
    $drivers = @(Get-PrinterDriver -ErrorAction Stop)
    $exact = $drivers | Where-Object { $_.Name -ieq 'Brother PT-2430PC' } | Select-Object -First 1
    if ($exact) { return $exact }

    $driverMatches = @($drivers | Where-Object {
        $_.Name -imatch 'PT[- ]?2430PC' -and $_.Name -inotmatch '\bLE\b'
    })
    if ($driverMatches.Count -eq 1) { return $driverMatches[0] }
    if ($driverMatches.Count -gt 1) {
        $names = ($driverMatches | ForEach-Object { $_.Name }) -join ', '
        throw "Multiple PT-2430PC drivers are registered ($names)."
    }
    return $null
}

function Resolve-PortMonitorDll {
    if ($DllPath) {
        if (-not (Test-Path -LiteralPath $DllPath)) {
            throw "Port monitor DLL not found: $DllPath"
        }
        return (Resolve-Path -LiteralPath $DllPath).Path
    }
    foreach ($candidate in @(
        (Join-Path $PSScriptRoot "driver\$($script:MonitorDllName)"),
        (Join-Path $PSScriptRoot $script:MonitorDllName)
    )) {
        if (Test-Path -LiteralPath $candidate) {
            return (Resolve-Path -LiteralPath $candidate).Path
        }
    }
    throw "$($script:MonitorDllName) not found under windows/driver. Run 'make -C windows/driver' or pass -DllPath."
}

function Stop-SpoolerForMonitorUpdate {
    Stop-Service -Name Spooler -Force -ErrorAction SilentlyContinue
    $deadline = (Get-Date).AddSeconds(10)
    while ((Get-Service -Name Spooler).Status -ne 'Stopped' -and (Get-Date) -lt $deadline) {
        Start-Sleep -Milliseconds 200
    }
    if ((Get-Service -Name Spooler).Status -ne 'Stopped') {
        Stop-Service -Name Spooler -Force
    }
    foreach ($processName in @('splwow64', 'PrintIsolationHost', 'printfilterpipelinesvc')) {
        Get-Process -Name $processName -ErrorAction SilentlyContinue |
            Stop-Process -Force -ErrorAction SilentlyContinue
    }
}

function Get-FileLockingProcesses([string]$Path) {
    $holders = @()
    foreach ($process in Get-Process -ErrorAction SilentlyContinue) {
        try {
            foreach ($module in $process.Modules) {
                if ($module.FileName -ieq $Path) {
                    $holders += "$($process.ProcessName)($($process.Id))"
                    break
                }
            }
        } catch {
        }
    }
    return $holders
}

function Copy-PortMonitorFile([string]$Source, [string]$Destination) {
    for ($attempt = 1; $attempt -le 15; $attempt++) {
        try {
            Copy-Item -LiteralPath $Source -Destination $Destination -Force -ErrorAction Stop
            return
        } catch {
            if ($attempt -eq 15) {
                $holders = @(Get-FileLockingProcesses -Path $Destination)
                $holderText = if ($holders.Count -gt 0) {
                    " Held by: $($holders -join ', ')."
                } else {
                    ' Close P-touch Editor and other printing apps, or reboot, then rerun.'
                }
                throw "Could not replace '$Destination': file is in use.$holderText Last error: $($_.Exception.Message)"
            }
            Start-Sleep -Milliseconds 500
        }
    }
}

function Copy-InstallFile([string]$Source, [string]$Destination) {
    for ($attempt = 1; $attempt -le 15; $attempt++) {
        try {
            Copy-Item -LiteralPath $Source -Destination $Destination -Force -ErrorAction Stop
            return
        } catch {
            if ($attempt -eq 15) {
                throw "Could not copy '$Source' to '$Destination': $($_.Exception.Message)"
            }
            Start-Sleep -Milliseconds 300
        }
    }
}

function Resolve-TrayMonitorExe {
    foreach ($candidate in @(
        (Join-Path $PSScriptRoot "app\bin\Release\net48\$($script:TrayExeName)"),
        (Join-Path $PSScriptRoot "app\$($script:TrayExeName)"),
        (Join-Path $PSScriptRoot $script:TrayExeName)
    )) {
        if (Test-Path -LiteralPath $candidate) {
            return (Resolve-Path -LiteralPath $candidate).Path
        }
    }
    return $null
}

function Install-TrayMonitor {
    param(
        [Parameter(Mandatory = $true)][string]$SourceExe,
        [Parameter(Mandatory = $true)][string]$Address,
        [Parameter(Mandatory = $true)][int]$Number
    )

    $installDir = Join-Path $env:ProgramFiles 'LabelStation'
    New-Item -ItemType Directory -Force -Path $installDir | Out-Null
    $destinationExe = Join-Path $installDir $script:TrayExeName
    $destinationConfig = Join-Path $installDir $script:TrayConfigName
    $sourceConfig = "$SourceExe.config"

    Get-Process -Name $script:TrayProcessName -ErrorAction SilentlyContinue |
        Stop-Process -Force -ErrorAction SilentlyContinue
    Start-Sleep -Milliseconds 300

    Copy-InstallFile -Source $SourceExe -Destination $destinationExe
    if (Test-Path -LiteralPath $sourceConfig) {
        Copy-InstallFile -Source $sourceConfig -Destination $destinationConfig
    }

    $pollInterval = 5
    $existing = Get-ItemProperty -LiteralPath $script:TrayConfigRegPath -ErrorAction SilentlyContinue
    $existingInterval = 0
    if ($existing -and $null -ne $existing.PollIntervalSeconds) {
        [void][int]::TryParse([string]$existing.PollIntervalSeconds, [ref]$existingInterval)
    }
    if ($existingInterval -ge 1 -and $existingInterval -le 3600) {
        $pollInterval = $existingInterval
    }

    New-Item -Path $script:TrayConfigRegPath -Force | Out-Null
    New-ItemProperty -LiteralPath $script:TrayConfigRegPath -Name 'Host' -Value $Address -PropertyType String -Force | Out-Null
    New-ItemProperty -LiteralPath $script:TrayConfigRegPath -Name 'Port' -Value $Number -PropertyType DWord -Force | Out-Null
    New-ItemProperty -LiteralPath $script:TrayConfigRegPath -Name 'PollIntervalSeconds' -Value $pollInterval -PropertyType DWord -Force | Out-Null
    New-ItemProperty -LiteralPath $script:TrayConfigRegPath -Name 'Autostart' -Value 1 -PropertyType DWord -Force | Out-Null

    New-Item -Path $script:TrayRunRegPath -Force | Out-Null
    New-ItemProperty -LiteralPath $script:TrayRunRegPath -Name $script:TrayRunValueName -Value ('"{0}"' -f $destinationExe) -PropertyType String -Force | Out-Null

    Write-Host "Installed tray monitor: $destinationExe"
    return $destinationExe
}

function Start-TrayMonitor([string]$ExePath) {
    $explorer = Join-Path $env:WINDIR 'explorer.exe'
    try {
        Start-Process -FilePath $explorer -ArgumentList ('"{0}"' -f $ExePath) -ErrorAction Stop | Out-Null
    } catch {
    }
    $deadline = (Get-Date).AddSeconds(5)
    while ((Get-Date) -lt $deadline) {
        if (Get-Process -Name $script:TrayProcessName -ErrorAction SilentlyContinue) {
            Write-Host "Started tray monitor: $ExePath"
            return
        }
        Start-Sleep -Milliseconds 200
    }
    Start-Process -FilePath $ExePath | Out-Null
    Write-Host "Started tray monitor: $ExePath"
}

function Install-PortMonitor {
    param([Parameter(Mandatory = $true)][string]$SourceDll)

    $spoolDrivers = Join-Path $env:WINDIR 'System32\spool\drivers\x64\3'
    $system32 = Join-Path $env:WINDIR 'System32'
    New-Item -ItemType Directory -Force -Path $spoolDrivers | Out-Null
    $spoolDll = Join-Path $spoolDrivers $script:MonitorDllName

    Stop-SpoolerForMonitorUpdate
    try {
        Copy-PortMonitorFile -Source $SourceDll -Destination $spoolDll
        Copy-PortMonitorFile -Source $SourceDll -Destination (Join-Path $system32 $script:MonitorDllName)
    } finally {
        Start-Service -Name Spooler
    }

    $monitorExists = Test-Path -LiteralPath $script:MonitorRegPath
    if (-not $monitorExists) {
        $info = New-Object LabelStationPortMonitorNative+MONITOR_INFO_2
        $info.pName = $script:MonitorName
        $info.pEnvironment = 'Windows x64'
        $info.pDLLName = $script:MonitorDllName
        $added = $false
        try {
            $added = [LabelStationPortMonitorNative]::AddMonitor($null, 2, [ref]$info)
        } catch {
            $added = $false
        }
        if (-not $added) {
            $info.pDLLName = $spoolDll
            try {
                $added = [LabelStationPortMonitorNative]::AddMonitor($null, 2, [ref]$info)
            } catch {
                $added = $false
            }
        }
        if (-not $added) {
            $lastError = [Runtime.InteropServices.Marshal]::GetLastWin32Error()
            Write-Warning "AddMonitor failed (Win32 error $lastError); registering the monitor in the registry."
            New-Item -Path $script:MonitorRegPath -Force | Out-Null
        }
    }

    if (-not (Test-Path -LiteralPath $script:MonitorRegPath)) {
        throw "Port monitor registry key was not created: $($script:MonitorRegPath)"
    }
    New-ItemProperty -LiteralPath $script:MonitorRegPath -Name 'Driver' -Value $script:MonitorDllName -PropertyType String -Force | Out-Null
    Write-Host "Port monitor ready: $($script:MonitorName) ($($script:MonitorDllName))"
}

function Register-LabelStationPort {
    param(
        [Parameter(Mandatory = $true)][string]$Name,
        [Parameter(Mandatory = $true)][string]$Address,
        [Parameter(Mandatory = $true)][int]$Number
    )

    $portsRoot = Join-Path $script:MonitorRegPath 'Ports'
    $portKey = Join-Path $portsRoot $Name
    New-Item -Path $portsRoot -Force | Out-Null
    New-Item -Path $portKey -Force | Out-Null
    New-ItemProperty -LiteralPath $portKey -Name 'IPAddress' -Value $Address -PropertyType String -Force | Out-Null
    New-ItemProperty -LiteralPath $portKey -Name 'HostName' -Value $Address -PropertyType String -Force | Out-Null
    New-ItemProperty -LiteralPath $portKey -Name 'PortNumber' -Value $Number -PropertyType DWord -Force | Out-Null
    Write-Host "Registered port '$Name' -> http://${Address}:${Number}/peetouch/raw"
}

function Wait-PrinterPort([string]$Name, [int]$TimeoutSeconds = 5) {
    $script:LastPrinterPortError = $null
    $deadline = (Get-Date).AddSeconds($TimeoutSeconds)
    do {
        $port = $null
        try {
            $port = Get-PrinterPort -Name $Name -ErrorAction Stop
        } catch {
            $script:LastPrinterPortError = $_.Exception.Message
        }
        if ($port) {
            return $port
        }
        Start-Sleep -Milliseconds 250
    } while ((Get-Date) -lt $deadline)
    return $null
}

function Resolve-PrinterRegistryPath([string]$Name) {
    $printersReg = 'HKLM:\SYSTEM\CurrentControlSet\Control\Print\Printers'
    $directPath = Join-Path $printersReg $Name
    if (Test-Path -LiteralPath $directPath) {
        return $directPath
    }
    foreach ($key in Get-ChildItem -LiteralPath $printersReg) {
        $properties = Get-ItemProperty -LiteralPath $key.PSPath -Name 'Name' -ErrorAction SilentlyContinue
        if ($properties -and $properties.Name -eq $Name) {
            return $key.PSPath
        }
    }
    throw "Printer registry key not found for '$Name'."
}

function Enable-PrinterBidiSupport([string]$Name) {
    $queueReg = Resolve-PrinterRegistryPath -Name $Name
    if ($null -ne (Get-ItemProperty -LiteralPath $queueReg -Name 'EnableBIDI' -ErrorAction SilentlyContinue)) {
        Remove-ItemProperty -LiteralPath $queueReg -Name 'EnableBIDI' -ErrorAction SilentlyContinue
    }
    $printer = Get-Printer -Name $Name
    if ($printer.EnableBIDI) {
        return $false
    }
    $attributes = [uint32](Get-ItemProperty -LiteralPath $queueReg -Name 'Attributes' -ErrorAction Stop).Attributes
    if (($attributes -band [uint32]$script:PrinterAttributeEnableBidi) -ne 0) {
        return $false
    }
    $attributes = [uint32]($attributes -bor [uint32]$script:PrinterAttributeEnableBidi)
    Stop-Service -Name Spooler -Force
    try {
        New-ItemProperty -LiteralPath $queueReg -Name 'Attributes' -Value $attributes -PropertyType DWord -Force | Out-Null
    } finally {
        Start-Service -Name Spooler
    }
    return $true
}

if (-not (Test-IsAdministrator)) {
    throw 'Run this script from an elevated (Administrator) PowerShell window.'
}
if (-not [Environment]::Is64BitProcess) {
    throw 'Run this script from 64-bit PowerShell (%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe).'
}

$PrinterIP = Resolve-PrinterIPv4 -HostOrAddress $PrinterHost
$sourceDll = Resolve-PortMonitorDll

if (-not $PortName) {
    $ipPart = $PrinterIP -replace '\.', '_'
    $basePort = "PTLAN_$ipPart"
    $ourPortKey = Join-Path (Join-Path $script:MonitorRegPath 'Ports') $basePort
    $standardPortKey = "HKLM:\SYSTEM\CurrentControlSet\Control\Print\Monitors\Standard TCP/IP Port\Ports\$basePort"
    if (Test-Path -LiteralPath $ourPortKey) {
        $PortName = $basePort
    } elseif ((Test-Path -LiteralPath $standardPortKey) -or (Get-PrinterPort -Name $basePort -ErrorAction SilentlyContinue)) {
        $PortName = "${basePort}_LS"
    } else {
        $PortName = $basePort
    }
}

Write-Host "Using port monitor DLL: $sourceDll"
Install-PortMonitor -SourceDll $sourceDll
Register-LabelStationPort -Name $PortName -Address $PrinterIP -Number $PortNumber

$driver = Get-InstalledPt243Driver
if (-not $driver) {
    throw 'Printer driver "Brother PT-2430PC" is not registered with Windows. Install it with the official Brother installer first.'
}
$DriverName = $driver.Name
Write-Host "Using installed driver: $DriverName"

Stop-Service -Name Spooler -Force
Start-Service -Name Spooler
$existingPort = Wait-PrinterPort -Name $PortName -TimeoutSeconds 5
if (-not $existingPort) {
    Write-Warning "Port '$PortName' is not visible to the spooler yet; restarting spooler once more."
    Restart-Service -Name Spooler -Force
    $existingPort = Wait-PrinterPort -Name $PortName -TimeoutSeconds 5
}
if (-not $existingPort) {
    $monitorDll = Get-ItemProperty -LiteralPath $script:MonitorRegPath -Name 'Driver' -ErrorAction SilentlyContinue
    $driverValue = if ($monitorDll) { $monitorDll.Driver } else { '<missing>' }
    $systemDll = Join-Path $env:WINDIR 'System32\labelstation_portmon.dll'
    $spoolDll = Join-Path $env:WINDIR 'System32\spool\drivers\x64\3\labelstation_portmon.dll'
    $lines = @(
        "Custom port '$PortName' is not visible to the spooler.",
        "Monitor key: $($script:MonitorRegPath) (Driver='$driverValue').",
        "Monitor DLL: System32=$(Test-Path -LiteralPath $systemDll), spool=$(Test-Path -LiteralPath $spoolDll)."
    )
    if ($script:LastPrinterPortError) {
        $lines += "Get-PrinterPort: $($script:LastPrinterPortError)"
    }
    try {
        $events = Get-WinEvent -FilterHashtable @{ LogName = 'Microsoft-Windows-PrintService/Admin'; StartTime = (Get-Date).AddMinutes(-2) } -MaxEvents 5 -ErrorAction Stop
        foreach ($event in $events) {
            $lines += "Spooler event $($event.Id): $($event.Message -replace '\s+', ' ')"
        }
    } catch {
    }
    throw ($lines -join "`n")
}
if ($existingPort.PortMonitor -and $existingPort.PortMonitor -ne $script:MonitorName) {
    throw "Port '$PortName' already exists and belongs to '$($existingPort.PortMonitor)'. Use another -PortName."
}

$existingQueue = Get-Printer -Name $QueueName -ErrorAction SilentlyContinue
if ($existingQueue) {
    if ($existingQueue.PortName -ne $PortName) {
        Write-Warning "Removing existing queue '$QueueName' (port '$($existingQueue.PortName)') and recreating it on '$PortName'."
        Remove-Printer -Name $QueueName -Confirm:$false
        $existingQueue = $null
    }
}

if (-not $existingQueue) {
    $added = $false
    try {
        Add-Printer -Name $QueueName -DriverName $DriverName -PortName $PortName -ErrorAction Stop | Out-Null
        $added = $true
    } catch {
        Write-Warning "Add-Printer failed: $($_.Exception.Message). Restarting spooler and retrying."
    }
    if (-not $added) {
        Restart-Service -Name Spooler -Force
        $null = Wait-PrinterPort -Name $PortName -TimeoutSeconds 5
        Add-Printer -Name $QueueName -DriverName $DriverName -PortName $PortName -ErrorAction Stop | Out-Null
    }
} else {
    Write-Host "Printer queue already exists: $QueueName"
}

if (Enable-PrinterBidiSupport -Name $QueueName) {
    Write-Host 'Enabled bidirectional printer support; restarting spooler.'
    Restart-Service -Name Spooler -Force
}

$traySource = Resolve-TrayMonitorExe
if ($traySource) {
    $trayExe = Install-TrayMonitor -SourceExe $traySource -Address $PrinterIP -Number $PortNumber
    Start-TrayMonitor -ExePath $trayExe
} else {
    Write-Warning "Tray monitor '$($script:TrayExeName)' not found; skipping tray monitor installation."
}

Write-Host ''
Write-Host 'Configured printer:'
Get-Printer -Name $QueueName | Select-Object Name, DriverName, PortName, PrinterStatus, EnableBIDI | Format-List
Write-Host 'Configured port:'
Get-PrinterPort -Name $PortName -ErrorAction SilentlyContinue | Select-Object Name, PortMonitor, Description | Format-List
