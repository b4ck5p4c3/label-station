#Requires -Version 5.1
#Requires -RunAsAdministrator
<#
.SYNOPSIS
Adds a network printer queue for the Brother PT-2430PC connected through LabelStation.

.DESCRIPTION
Assumes the Brother PT-2430PC driver is registered in Windows. Creates a
Standard TCP/IP Port pointing at the LabelStation ESP32 and a printer queue
using the installed driver.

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
$script:PrinterAttributeEnableBidi = 0x0800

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

    $attributes = [int](Get-ItemProperty -LiteralPath $queueReg -Name 'Attributes' -ErrorAction Stop).Attributes
    if ($attributes -band $script:PrinterAttributeEnableBidi) {
        return $false
    }

    $attributes = $attributes -bor $script:PrinterAttributeEnableBidi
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

$driver = Get-InstalledPt243Driver
if (-not $driver) {
    throw 'Printer driver "Brother PT-2430PC" is not registered with Windows. Install it with the official Brother installer first.'
}
$DriverName = $driver.Name
Write-Host "Using installed driver: $DriverName"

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
    # The PT-2430PC language monitor reads the 32-byte ESC i S reply over the
    # TCP backchannel, so keep the port's own SNMP poller disabled.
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

if (Enable-PrinterBidiSupport -Name $QueueName) {
    Write-Host 'Enabled bidirectional printer support for ESC i S status replies; restarting the print spooler.'
    Restart-Service -Name Spooler -Force
    $configuredPrinter = Get-Printer -Name $QueueName
    if (-not $configuredPrinter.EnableBIDI) {
        Write-Warning "EnableBIDI is still disabled for '$QueueName'. Set it manually in Printer Properties -> Ports -> Enable bidirectional support."
    }
}

Write-Host ''
Write-Host 'Configured printer:'
Get-Printer -Name $QueueName | Select-Object Name, DriverName, PortName, PrinterStatus, EnableBIDI | Format-List
Write-Host 'Configured port:'
Get-PrinterPort -Name $PortName | Select-Object Name, PrinterHostAddress, PortNumber, SNMPEnabled | Format-List
