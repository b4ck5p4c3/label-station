#Requires -Version 5.1
#Requires -RunAsAdministrator
<#
.SYNOPSIS
Adds a network printer queue for the Brother PT-2430PC connected through LabelStation.

.DESCRIPTION
Assumes the Brother PT-2430PC driver was installed normally with the official
Brother installer (driver files in the default spool driver directory and the
driver registered in Windows). Creates a Standard TCP/IP Port pointing at the
LabelStation ESP32 and a printer queue using the installed driver.

.PARAMETER PrinterHost
IPv4 address or DNS hostname of the LabelStation ESP32. Hostnames are resolved to IPv4.
Use -PrinterIP as an alias.

.PARAMETER QueueName
Optional Windows printer queue name. Defaults to "Brother PT-2430PC" when free.

.PARAMETER PortName
Optional TCP/IP port name. Defaults to "PTLAN_<ip with underscores>" so the
installed P-touch language monitor recognizes it as a LAN port.

.PARAMETER PortNumber
TCP port on the ESP32. Defaults to 9100.

.EXAMPLE
.\scripts\add_pt2430pc_network_printer.ps1 192.168.1.50

.EXAMPLE
.\scripts\add_pt2430pc_network_printer.ps1 labelstation.int.bksp.in

.EXAMPLE
.\scripts\add_pt2430pc_network_printer.ps1 192.168.1.50 -QueueName "Brother PT-2430PC ESP32"
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true, Position = 0)]
    [ValidateNotNullOrEmpty()]
    [Alias('PrinterIP')]
    [string]$PrinterHost,

    [Parameter(Position = 1)]
    [string]$QueueName,

    [string]$PortName,

    [ValidateRange(1, 65535)]
    [int]$PortNumber = 9100
)

$ErrorActionPreference = 'Stop'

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
            throw "Printer address must be an IPv4 address or a hostname resolving to IPv4, got '$HostOrAddress'."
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

function Get-DefaultDriverDirectory {
    $root = Join-Path $env:SystemRoot 'System32\spool\drivers'
    $candidates = @(
        (Join-Path $root 'x64\3'),
        (Join-Path $root 'W32X86\3'),
        (Join-Path $root 'ARM64\3')
    )
    foreach ($dir in $candidates) {
        if ((Test-Path -LiteralPath (Join-Path $dir 'pt243v.dll')) -and
            (Test-Path -LiteralPath (Join-Path $dir 'pt243ad.ptd')) -and
            (Test-Path -LiteralPath (Join-Path $dir 'pt243l.dll'))) {
            return $dir
        }
    }
    return $null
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
        throw "Multiple PT-2430PC drivers are registered ($names). Pass a clean installation or remove the extra driver."
    }
    return $null
}

function Get-PortRegistryPath([string]$Name) {
    return "HKLM:\SYSTEM\CurrentControlSet\Control\Print\Monitors\Standard TCP/IP Port\Ports\$Name"
}

if (-not (Test-IsAdministrator)) {
    throw 'Run this script from an elevated (Administrator) PowerShell window.'
}

$printerTarget = $PrinterHost
$PrinterIP = Resolve-PrinterIPv4 -HostOrAddress $printerTarget
if ($PrinterIP -ne $printerTarget) {
    Write-Host "Resolved '$printerTarget' to $PrinterIP"
}

$queueNameExplicit = $PSBoundParameters.ContainsKey('QueueName')
if (-not $QueueName) {
    $QueueName = 'Brother PT-2430PC'
}
if (-not $PortName) {
    $ipPart = $PrinterIP -replace '\.', '_'
    $PortName = "PTLAN_$ipPart"
}

$driverDir = Get-DefaultDriverDirectory
if (-not $driverDir) {
    throw 'PT-2430PC driver files were not found in the default Windows spool driver directory. Install the driver with the official Brother installer first.'
}
Write-Host "Driver files found in: $driverDir"

$driver = Get-InstalledPt243Driver
if (-not $driver) {
    throw 'Printer driver "Brother PT-2430PC" is not registered with Windows. Install it with the official Brother installer first.'
}
$DriverName = $driver.Name
Write-Host "Using installed driver: $DriverName"

$brotherReg = 'HKLM:\SOFTWARE\Brother Industries, Ltd.\P-touch\Driver\3.0\Brother PT-2430PC'
if (-not (Test-Path -LiteralPath $brotherReg)) {
    Write-Warning "Brother driver registry key was not found at: $brotherReg"
}

$existingPort = Get-PrinterPort -Name $PortName -ErrorAction SilentlyContinue
if ($existingPort) {
    $existingAddress = $existingPort.PrinterHostAddress
    if ($existingAddress) {
        $sameAddress = $existingAddress -ieq $PrinterIP -or $existingAddress -ieq $printerTarget
        if (-not $sameAddress) {
            try {
                $sameAddress = (Resolve-PrinterIPv4 -HostOrAddress $existingAddress) -eq $PrinterIP
            } catch {
                $sameAddress = $false
            }
        }
        if (-not $sameAddress) {
            throw "Port '$PortName' already exists and points to '$existingAddress', not '$PrinterIP'. Use -PortName to choose another name."
        }
    }
    Write-Host "Port already exists: $PortName"
} else {
    Write-Host "Creating TCP/IP port '$PortName' -> ${PrinterIP}:${PortNumber}"
    try {
        Add-PrinterPort -Name $PortName -PrinterHostAddress $PrinterIP -SNMPEnabled $false -ErrorAction Stop | Out-Null
    } catch {
        Add-PrinterPort -Name $PortName -PrinterHostAddress $PrinterIP | Out-Null
    }
}

$portReg = Get-PortRegistryPath -Name $PortName
if (Test-Path -LiteralPath $portReg) {
    # The standard port monitor defaults to RAW 9100; make sure it matches explicitly.
    if ($null -eq (Get-ItemProperty -LiteralPath $portReg -Name 'Protocol' -ErrorAction SilentlyContinue)) {
        New-ItemProperty -LiteralPath $portReg -Name 'Protocol' -Value 1 -PropertyType DWord -Force | Out-Null
    } else {
        Set-ItemProperty -LiteralPath $portReg -Name 'Protocol' -Value 1
    }
    if ($null -eq (Get-ItemProperty -LiteralPath $portReg -Name 'PortNumber' -ErrorAction SilentlyContinue)) {
        New-ItemProperty -LiteralPath $portReg -Name 'PortNumber' -Value $PortNumber -PropertyType DWord -Force | Out-Null
    } else {
        Set-ItemProperty -LiteralPath $portReg -Name 'PortNumber' -Value $PortNumber
    }
    # The ESP32 does not run a Windows port SNMP agent (Editor queries status directly).
    New-ItemProperty -LiteralPath $portReg -Name 'SNMPEnabled' -Value 0 -PropertyType DWord -Force | Out-Null
}

$existingQueue = Get-Printer -Name $QueueName -ErrorAction SilentlyContinue
if ($existingQueue) {
    if ($existingQueue.PortName -ne $PortName) {
        if ($queueNameExplicit) {
            throw "Printer queue '$QueueName' already exists on port '$($existingQueue.PortName)'. Pass -QueueName with a free name or remove the existing queue."
        }
        $fallbackName = "Brother PT-2430PC (ESP32 $PrinterIP)"
        Write-Warning "Printer queue '$QueueName' already exists on port '$($existingQueue.PortName)'. Using '$fallbackName' instead."
        $QueueName = $fallbackName
        $existingQueue = Get-Printer -Name $QueueName -ErrorAction SilentlyContinue
    }
    if ($existingQueue) {
        if ($existingQueue.PortName -ne $PortName) {
            throw "Printer queue '$QueueName' already exists on port '$($existingQueue.PortName)'. Pass -QueueName with a free name."
        }
    }
}

if (-not $existingQueue) {
    Write-Host "Creating printer queue '$QueueName' using driver '$DriverName' on port '$PortName'"
    Add-Printer -Name $QueueName -DriverName $DriverName -PortName $PortName | Out-Null
} else {
    Write-Host "Printer queue already exists: $QueueName"
    if ($existingQueue.DriverName -ne $DriverName) {
        Write-Warning "Existing queue uses driver '$($existingQueue.DriverName)', expected '$DriverName'. Remove and recreate it if printing fails."
    }
}

Write-Host ''
Write-Host 'Configured printer:'
Get-Printer -Name $QueueName | Select-Object Name, DriverName, PortName, PrinterStatus | Format-List
Write-Host 'Configured port:'
Get-PrinterPort -Name $PortName | Select-Object Name, PrinterHostAddress, PortNumber, SNMPEnabled | Format-List
