# set-laa.ps1: gives a 32-bit gta_sa.exe 4 GB of address space instead of 2 GB on a 64-bit Windows.
#
# It sets one bit in the exe's header, "this program can handle addresses above 2 GB", which Windows reads when the
# game starts. Nothing else in the file is touched, and the file as it was is kept beside it as
# gta_sa.exe.before-laa.bak. Run it through set-laa.bat:
#   set-laa.bat                  the gta_sa.exe in this folder or the one above it
#   set-laa.bat "D:\Games\GTA San Andreas\gta_sa.exe"      (or drag the exe onto set-laa.bat)
#   set-laa.bat -Undo            take the bit out again
# By Amelia; MIT licence. Plain ASCII on purpose: Windows PowerShell 5.1 reads scripts in the system's code page.
param([string]$Exe = "", [switch]$Undo)
$ErrorActionPreference = "Stop"

if ($Exe -eq "") {
    foreach ($dir in @($PSScriptRoot, (Split-Path -Parent $PSScriptRoot))) {
        if ($dir) { $try = Join-Path $dir "gta_sa.exe"; if (Test-Path -LiteralPath $try -PathType Leaf) { $Exe = $try; break } }
    }
    if ($Exe -eq "") {
        Write-Host "No gta_sa.exe in this folder or the one above it."
        Write-Host "Put set-laa.bat and set-laa.ps1 in the game's folder, or drag gta_sa.exe onto set-laa.bat."
        exit 2
    }
}
if (-not (Test-Path -LiteralPath $Exe -PathType Leaf)) { Write-Host "Not a file: $Exe"; exit 2 }
$Exe = (Resolve-Path -LiteralPath $Exe).ProviderPath
Write-Host "File: $Exe"

try { $bytes = [System.IO.File]::ReadAllBytes($Exe) }
catch { Write-Host "It cannot be read: $($_.Exception.Message)"; exit 3 }

# The header: "MZ", the place of "PE\0\0" at 0x3C, then the machine (0x14C is 32-bit x86) and, 22 bytes in, the flags.
$ok = $bytes.Length -ge 0x200 -and $bytes[0] -eq 0x4D -and $bytes[1] -eq 0x5A
if ($ok) {
    $pe = [System.BitConverter]::ToInt32($bytes, 0x3C)
    $ok = $pe -ge 0x40 -and ($pe + 24) -le $bytes.Length -and $bytes[$pe] -eq 0x50 -and $bytes[$pe + 1] -eq 0x45 -and $bytes[$pe + 2] -eq 0 -and $bytes[$pe + 3] -eq 0
}
if (-not $ok) { Write-Host "This is not a Windows program file. Nothing was changed."; exit 4 }
$machine = [System.BitConverter]::ToUInt16($bytes, $pe + 4)
$flags = [System.BitConverter]::ToUInt16($bytes, $pe + 22)
if ($machine -ne 0x14C) { Write-Host "This is not a 32-bit program, so it has no 2 GB limit to lift. Nothing was changed."; exit 4 }
if (($flags -band 0x2000) -ne 0) { Write-Host "This is a DLL, not a program. Nothing was changed."; exit 4 }

$has = ($flags -band 0x20) -ne 0
if ($Undo) {
    if (-not $has) { Write-Host "The large-address flag is not set. Nothing to undo."; exit 0 }
    $new = $flags -band (-bnot 0x20)
} else {
    if ($has) { Write-Host "The large-address flag is already set: this exe gets 4 GB on a 64-bit Windows. Nothing to do."; exit 0 }
    $new = $flags -bor 0x20
}

$backup = "$Exe.before-laa.bak"
try {
    if (-not (Test-Path -LiteralPath $backup)) {
        [System.IO.File]::Copy($Exe, $backup)
        Write-Host "The file as it was is kept as: $backup"
    }
    $bytes[$pe + 22] = [byte]($new -band 0xFF)
    $bytes[$pe + 23] = [byte](($new -shr 8) -band 0xFF)
    [System.IO.File]::WriteAllBytes($Exe, $bytes)
} catch {
    Write-Host "The file could not be written: $($_.Exception.Message)"
    Write-Host "Close the game first. If it sits under Program Files, right-click set-laa.bat and choose 'Run as administrator',"
    Write-Host "or clear 'Read-only' in the file's properties."
    exit 5
}

$check = [System.IO.File]::ReadAllBytes($Exe)
$now = ([System.BitConverter]::ToUInt16($check, $pe + 22) -band 0x20) -ne 0
if ($Undo) {
    if ($now) { Write-Host "The flag is still set; something put the file back."; exit 5 }
    Write-Host "Done: the large-address flag is off again (2 GB)."
} else {
    if (-not $now) { Write-Host "The flag did not stick; something put the file back."; exit 5 }
    Write-Host "Done: the large-address flag is set. On a 64-bit Windows the game now gets 4 GB of address space."
    Write-Host "safixes.log says so at the next start ('address space: 4096 MB')."
}
exit 0
