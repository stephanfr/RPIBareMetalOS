# Copyright 2026 Stephan Friedl. All rights reserved.
# Use of this source code is governed by a BSD-style
# license that can be found in the LICENSE file.

<#
.SYNOPSIS
    Waits for a Raspberry Pi boot card to be inserted, and brings it up to date with a build.

.DESCRIPTION
    Works in Windows PowerShell 5.1 and PowerShell 7.  It runs until Ctrl+C, and updates each card as it is inserted, and
    one that is in already.

    A boot card is a removable drive named RPI BOOT, or one that has kernel8.img and config.txt.  No other drive is touched.

    Files that differ are copied and read back.  Programs that the build doesn't have are removed from the card's drivers and
    services folders, and so are the files of the board tests, the folder tests among them, when the build is a release.  Everything else on the card stays,
    and so does its cmdline.txt, which may have settings of its own.

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File sync_card.ps1 -Image C:\src\RPIBareMetalOS\rpibaremetalos\image
.EXAMPLE
    powershell -ExecutionPolicy Bypass -File sync_card.ps1 -Image C:\src\RPIBareMetalOS\rpibaremetalos\image -Build release -Eject
.EXAMPLE
    powershell -ExecutionPolicy Bypass -File sync_card.ps1 -Image C:\src\RPIBareMetalOS\rpibaremetalos\image -Card E:\
#>
param(
    [string]$Image,             # the folder that has debug and release in it; by default, that of the script's repository
    [ValidateSet('debug', 'release')]
    [string]$Build = 'debug',
    [string]$Label = 'RPI BOOT',
    [string]$Card,              # updates the card at this path now, and doesn't wait for one
    [switch]$ReplaceCmdline,    # copies cmdline.txt too
    [switch]$Eject              # ejects the card once it is up to date
)

$ErrorActionPreference = 'Stop'

$REQUIRED = @('kernel8.img', 'boot_bundle.bin', 'supervisor.bin', 'config.txt', 'drivers', 'services')
$TEST_FILES = @('tests', 'hello.bin', 'hypervisor.bin', 'hypervisor_v0_2.bin', 'hypervisor_unsigned.bin')
$KERNEL = 'kernel8.img'

function Test-SameFile([string]$First, [string]$Second) {
    if (-not (Test-Path -LiteralPath $Second -PathType Leaf)) { return $false }
    if ((Get-Item -LiteralPath $First).Length -ne (Get-Item -LiteralPath $Second).Length) { return $false }

    return (Get-FileHash -LiteralPath $First).Hash -eq (Get-FileHash -LiteralPath $Second).Hash
}

function Copy-Checked([string]$From, [string]$To) {
    $folder = Split-Path -Parent $To
    if (-not (Test-Path -LiteralPath $folder)) { [void](New-Item -ItemType Directory -Path $folder) }

    Copy-Item -LiteralPath $From -Destination $To -Force
    if (-not (Test-SameFile $From $To)) { throw "$To doesn't read back as it was written" }
}

function Update-Card([string]$Source, [string]$Root) {
    foreach ($name in $REQUIRED) {
        if (-not (Test-Path -LiteralPath (Join-Path $Source $name))) { throw "$Source has no ${name}: build it first" }
    }

    $Source = (Get-Item -LiteralPath $Source).FullName
    $files = @(Get-ChildItem -LiteralPath $Source -Recurse -File | ForEach-Object { $_.FullName.Substring($Source.Length).TrimStart('\', '/') })
    $changed = @()

    foreach ($file in $files) {
        $target = Join-Path $Root $file
        if (Test-SameFile (Join-Path $Source $file) $target) { continue }

        if (($file -eq 'cmdline.txt') -and (Test-Path -LiteralPath $target) -and -not $ReplaceCmdline) {
            Write-Host '  kept     cmdline.txt, which differs from the build''s (-ReplaceCmdline copies it)' -ForegroundColor Yellow
            continue
        }

        $changed += $file
    }

    $stale = @()
    foreach ($folder in 'drivers', 'services') {
        $path = Join-Path $Root $folder
        if (Test-Path -LiteralPath $path) {
            $stale += @(Get-ChildItem -LiteralPath $path -File | Where-Object { $_.Extension -in '.drv', '.svc' } |
                        ForEach-Object { Join-Path $folder $_.Name } | Where-Object { $files -notcontains $_ })
        }
    }
    $stale += @($TEST_FILES | Where-Object { -not (Test-Path -LiteralPath (Join-Path $Source $_)) -and (Test-Path -LiteralPath (Join-Path $Root $_)) })

    if (($changed.Count + $stale.Count) -eq 0) {
        Write-Host '  already up to date' -ForegroundColor Green
        return
    }

    #  The kernel goes first and comes back last: a card pulled out in between doesn't boot, rather than run a mixture.

    $kernel_target = Join-Path $Root $KERNEL
    if (Test-Path -LiteralPath $kernel_target) { Remove-Item -LiteralPath $kernel_target -Force }

    foreach ($file in $stale) {
        Remove-Item -LiteralPath (Join-Path $Root $file) -Recurse -Force
        Write-Host "  removed  $file"
    }

    foreach ($file in ($changed | Where-Object { $_ -ne $KERNEL })) {
        Copy-Checked (Join-Path $Source $file) (Join-Path $Root $file)
        Write-Host "  copied   $file"
    }

    Copy-Checked (Join-Path $Source $KERNEL) $kernel_target
    if ($changed -contains $KERNEL) { Write-Host "  copied   $KERNEL" }

    Write-Host "  up to date: $($changed.Count) copied, $($stale.Count) removed" -ForegroundColor Green
}

function Test-BootCard([System.IO.DriveInfo]$Drive) {
    if (($Drive.DriveType -ne [System.IO.DriveType]::Removable) -or -not $Drive.IsReady) { return $false }
    if ($Drive.VolumeLabel -eq $Label) { return $true }

    $root = $Drive.RootDirectory.FullName
    return (Test-Path -LiteralPath (Join-Path $root $KERNEL)) -and (Test-Path -LiteralPath (Join-Path $root 'config.txt'))
}

function Dismount-Card([string]$Root) {
    $drive = (New-Object -ComObject Shell.Application).Namespace(17).ParseName($Root.Substring(0, 2))
    if ($drive) { $drive.InvokeVerb('Eject') }
}

if (-not $Image) { $Image = Join-Path (Split-Path -Parent (Split-Path -Parent $PSScriptRoot)) 'image' }
$source = Join-Path $Image $Build

if (-not (Test-Path -LiteralPath $source)) {
    Write-Host "There is no folder $source.  Name the one that has $Build in it with -Image." -ForegroundColor Red
    exit 1
}

if ($Card) {
    try {
        Write-Host "$Card, from ${source}:"
        Update-Card $source $Card
        exit 0
    }
    catch {
        Write-Host "  FAILED: $_" -ForegroundColor Red
        exit 1
    }
}

Write-Host "Waiting for boot cards, to update them from $source.  Ctrl+C ends."
$seen = @{}

while ($true) {
    $present = @{}

    foreach ($drive in [System.IO.DriveInfo]::GetDrives()) {
        $root = $drive.Name
        try {
            if (-not $drive.IsReady) { continue }
            $present[$root] = $true
            if ($seen[$root] -or -not (Test-BootCard $drive)) { continue }

            Write-Host "$(Get-Date -Format 'HH:mm:ss')  $root ($($drive.VolumeLabel)), from ${source}:"
            Update-Card $source $root
            if ($Eject) { Dismount-Card $root; Write-Host '  ejected' }
            Write-Host 'Done with this card: take it out.  Waiting for the next one; Ctrl+C ends.'
        }
        catch {
            Write-Host "  FAILED: $_" -ForegroundColor Red
            Write-Host '  Take the card out and insert it again to retry.' -ForegroundColor Red
        }
    }

    $seen = $present
    Start-Sleep -Seconds 2
}
