param(
    [string]$Ejecutable = (Join-Path $PSScriptRoot 'BateriaBluetooth.exe'),
    [ValidatePattern('^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)$')]
    [string]$Version
)

$ErrorActionPreference = 'Stop'
$payload = Get-Item -LiteralPath $Ejecutable
if ($payload.PSIsContainer -or $payload.Extension -ne '.exe') { throw 'Selecciona un ejecutable .exe.' }
& "$PSScriptRoot\VerificarRutas.ps1" -Ejecutable $payload.FullName
$info = $payload.VersionInfo
$fileVersion = if ($info.FileVersion) {
    '{0}.{1}.{2}.{3}' -f $info.FileMajorPart, $info.FileMinorPart, $info.FileBuildPart, $info.FilePrivatePart
} else { '' }
if (!$Version) {
    if (!$fileVersion) { throw 'Para un ejecutable sin versión, indica -Version.' }
    $Version = ([version]$fileVersion).ToString(3)
}
$productVersion = [version]$Version
if ($productVersion.Major -gt 255 -or $productVersion.Minor -gt 255 -or $productVersion.Build -gt 65535) {
    throw 'La version excede los limites de Windows Installer.'
}
$bytes = [IO.File]::ReadAllBytes($payload.FullName)
$peOffset = [BitConverter]::ToInt32($bytes, 0x3c)
$machine = [BitConverter]::ToUInt16($bytes, $peOffset + 4)
$platform = switch ($machine) {
    0x014c { 'Intel' }
    0x8664 { 'x64' }
    default { throw ('Arquitectura PE no compatible: 0x{0:X}' -f $machine) }
}
$attributes = if ($platform -eq 'x64') { 260 } else { 4 }
$codepage = [Text.Encoding]::GetEncoding(1252)
$productName = 'Batería inalámbrica'

function Invoke-ComMember($object, $member, $operation, $arguments) {
    $nativeArguments = [object[]]::new($arguments.Count)
    for ($index = 0; $index -lt $arguments.Count; $index++) {
        $nativeArguments[$index] = $arguments[$index].PSObject.BaseObject
    }
    $object.GetType().InvokeMember($member, $operation, $null, $object, $nativeArguments)
}

function Import-Table($name, $columns, $types, $key, $rows) {
    $header = $columns, $types, (@($name) + $key -join "`t")
    $file = "$name.idt"
    $content = ($header + $rows) -replace '\|', "`t" -replace '\^', '|'
    [IO.File]::WriteAllLines((Join-Path $stage $file), $content, $codepage)
    Invoke-ComMember $database Import InvokeMethod @($stage, $file)
}

function Import-Sequence($name, $rows) {
    Import-Table $name 'Action|Condition|Sequence' 's72|S255|I2' 'Action' $rows
}

$buildId = [guid]::NewGuid().ToString('N')
$stage = (New-Item -ItemType Directory -Path (Join-Path $PSScriptRoot ".msi-$buildId")).FullName
$msi = Join-Path $stage 'BateriaBluetooth.msi'
$installer = $database = $summary = $view = $record = $null

try {
    Copy-Item -LiteralPath $payload.FullName -Destination (Join-Path $stage 'MonitorExe')
    @'
.OPTION EXPLICIT
.Set CabinetNameTemplate=Aplicacion.cab
.Set DiskDirectoryTemplate=.
.Set Cabinet=ON
.Set Compress=ON
.Set CompressionType=MSZIP
MonitorExe
'@ | Set-Content -LiteralPath (Join-Path $stage 'cab.ddf') -Encoding Ascii
    Push-Location $stage
    try {
        & "$env:WINDIR\System32\makecab.exe" /F cab.ddf | Out-Null
        if ($LASTEXITCODE -ne 0) { throw "makecab devolvio $LASTEXITCODE" }
    } finally { Pop-Location }

    $installer = New-Object -ComObject WindowsInstaller.Installer
    $database = Invoke-ComMember $installer OpenDatabase InvokeMethod @($msi, 3)
    [IO.File]::WriteAllLines((Join-Path $stage '_ForceCodepage.idt'), @('', '', "1252`t_ForceCodepage"), $codepage)
    Invoke-ComMember $database Import InvokeMethod @($stage, '_ForceCodepage.idt')
    $summary = Invoke-ComMember $database SummaryInformation GetProperty @(12)
    $metadata = @{
        1 = 1252; 2 = $productName; 3 = 'Instalador por usuario'; 4 = $productName;
        7 = "$platform;3082"; 9 = [guid]::NewGuid().ToString('B').ToUpperInvariant();
        14 = 500; 15 = 10; 19 = 2
    }
    foreach ($id in $metadata.Keys) {
        Invoke-ComMember $summary Property SetProperty @([int]$id, $metadata[$id])
    }
    Invoke-ComMember $summary Persist InvokeMethod @()

    $upgradeCode = '{CA049348-6DDA-47A0-8402-116FF67C16D1}'
    $sha = [Security.Cryptography.SHA256]::Create()
    try {
        $digest = $sha.ComputeHash([Text.Encoding]::ASCII.GetBytes("$upgradeCode/$Version"))
        $productCode = [guid]::new([byte[]]($digest[0..15])).ToString('B').ToUpperInvariant()
    } finally { $sha.Dispose() }

    Import-Table Property 'Property|Value' 's72|l0' 'Property' @(
        "ProductCode|$productCode", "UpgradeCode|$upgradeCode", "ProductVersion|$Version",
        "ProductName|$productName", "Manufacturer|$productName", 'ProductLanguage|3082',
        'ARPNOMODIFY|1',
        'SecureCustomProperties|OLDERVERSIONFOUND;NEWERVERSIONFOUND'
    )
    Import-Table Directory 'Directory|Directory_Parent|DefaultDir' 's72|S72|l255' 'Directory' @(
        'TARGETDIR||SourceDir', 'LocalAppDataFolder|TARGETDIR|.:.',
        'INSTALLDIR|LocalAppDataFolder|BATERIA^BateriaBluetooth',
        'DesktopFolder|TARGETDIR|.:.', 'ProgramMenuFolder|TARGETDIR|.:.'
    )
    Import-Table Component 'Component|ComponentId|Directory_|Attributes|Condition|KeyPath' 's72|S38|s72|i2|S255|S72' 'Component' @(
        "Monitor|{C2849B33-1AAC-480F-A853-72169523A344}|INSTALLDIR|$attributes||MonitorKey",
        "DesktopLink|{7623FB4A-5403-4271-82AC-32C6860FE626}|DesktopFolder|$attributes||DesktopKey",
        "MenuLink|{B27951E1-6401-425D-950B-9CD039D49CC6}|ProgramMenuFolder|$attributes||MenuKey"
    )
    Import-Table Feature 'Feature|Feature_Parent|Title|Description|Display|Level|Directory_|Attributes' 's38|S38|L64|L255|I2|i2|S72|i2' 'Feature' @(
        "Main||$productName|Monitor de batería para Windows|1|1|INSTALLDIR|0"
    )
    Import-Table FeatureComponents 'Feature_|Component_' 's38|s72' @('Feature_', 'Component_') @(
        'Main|Monitor', 'Main|DesktopLink', 'Main|MenuLink'
    )
    Import-Table File 'File|Component_|FileName|FileSize|Version|Language|Attributes|Sequence' 's72|s72|l255|i4|S72|S20|I2|i2' 'File' @(
        "MonitorExe|Monitor|BATERIA.EXE^BateriaBluetooth.exe|$($payload.Length)|$fileVersion||16384|1"
    )
    Import-Table Registry 'Registry|Root|Key|Name|Value|Component_' 's72|i2|l255|L255|L0|s72' 'Registry' @(
        'MonitorKey|1|Software\BateriaBluetooth|Executable|[#MonitorExe]|Monitor',
        'DesktopKey|1|Software\BateriaBluetooth|DesktopShortcut|#1|DesktopLink',
        'MenuKey|1|Software\BateriaBluetooth|StartMenuShortcut|#1|MenuLink'
    )
    Import-Table Shortcut 'Shortcut|Directory_|Name|Component_|Target|Arguments|Description|Hotkey|Icon_|IconIndex|ShowCmd|WkDir|DisplayResourceDLL|DisplayResourceId|DescriptionResourceDLL|DescriptionResourceId' 's72|s72|l128|s72|s72|S255|L255|I2|S72|I2|I2|S72|S255|I2|S255|I2' 'Shortcut' @(
        "DesktopShortcut|DesktopFolder|BATERIA^$productName|DesktopLink|[#MonitorExe]||Monitor de batería|||||INSTALLDIR||||",
        "MenuShortcut|ProgramMenuFolder|BATERIA^$productName|MenuLink|[#MonitorExe]||Monitor de batería|||||INSTALLDIR||||"
    )
    Import-Table Media 'DiskId|LastSequence|DiskPrompt|Cabinet|VolumeLabel|Source' 'i2|i2|L64|S255|S32|S72' 'DiskId' @(
        '1|1||#Aplicacion.cab||'
    )
    Import-Table Upgrade 'UpgradeCode|VersionMin|VersionMax|Language|Attributes|Remove|ActionProperty' 's38|S20|S20|S255|i4|S255|s72' @('UpgradeCode', 'VersionMin', 'VersionMax', 'Language', 'Attributes') @(
        "$upgradeCode||$Version||0||OLDERVERSIONFOUND", "$upgradeCode|$Version|||258||NEWERVERSIONFOUND"
    )
    $requirements = @(
        'Installed OR NOT NEWERVERSIONFOUND|Ya hay una versión igual o posterior instalada.',
        'NOT ALLUSERS|Este instalador se ejecuta para el usuario actual.'
    )
    if ($platform -eq 'x64') { $requirements += 'VersionNT64|Este instalador requiere Windows de 64 bits.' }
    Import-Table LaunchCondition 'Condition|Description' 's255|l255' 'Condition' $requirements
    $prepare = @('FindRelatedProducts|NOT Installed|25', 'LaunchConditions||100', 'CostInitialize||800', 'FileCost||900', 'CostFinalize||1000')
    Import-Sequence InstallUISequence ($prepare + 'ExecuteAction||1300')
    $startupCleanup = @()
    if ($fileVersion -and [version]$fileVersion -ge [version]'1.5.0.0') {
        # Run in the installing user's context before removing the executable.
        Import-Table CustomAction 'Action|Type|Source|Target' 's72|i2|S72|S255' 'Action' @(
            'RemoveUserStartup|1106|MonitorExe|--quitar-inicio'
        )
        $startupCleanup += 'RemoveUserStartup|REMOVE="ALL" AND NOT UPGRADINGPRODUCTCODE|2500'
    }
    Import-Sequence InstallExecuteSequence ($prepare + $startupCleanup + @(
        'InstallValidate||1400', 'InstallInitialize||1500', 'RemoveExistingProducts|OLDERVERSIONFOUND|1501',
        'ProcessComponents||1600', 'UnpublishFeatures||1800', 'RemoveRegistryValues||2600',
        'RemoveShortcuts||3200', 'RemoveFiles||3500', 'InstallFiles||4000', 'CreateShortcuts||4500',
        'WriteRegistryValues||5000', 'RegisterUser||6000', 'RegisterProduct||6100',
        'PublishFeatures||6300', 'PublishProduct||6400', 'InstallFinalize||6600'
    ))
    Import-Sequence AdminUISequence @('CostInitialize||800', 'FileCost||900', 'CostFinalize||1000', 'ExecuteAction||1300')
    Import-Sequence AdminExecuteSequence @(
        'CostInitialize||800', 'FileCost||900', 'CostFinalize||1000', 'InstallValidate||1400',
        'InstallInitialize||1500', 'InstallAdminPackage||3900', 'InstallFiles||4000', 'InstallFinalize||6600'
    )

    $view = Invoke-ComMember $database OpenView InvokeMethod @('INSERT INTO `_Streams` (`Name`, `Data`) VALUES (?, ?)')
    $record = Invoke-ComMember $installer CreateRecord InvokeMethod @(2)
    Invoke-ComMember $record StringData SetProperty @(1, 'Aplicacion.cab')
    Invoke-ComMember $record SetStream InvokeMethod @(2, (Join-Path $stage 'Aplicacion.cab'))
    Invoke-ComMember $view Execute InvokeMethod @($record)
    Invoke-ComMember $view Close InvokeMethod @()
    Invoke-ComMember $database Commit InvokeMethod @()
    $destination = Join-Path $PSScriptRoot "BateriaBluetooth-$Version.msi"
    Copy-Item -LiteralPath $msi -Destination $destination -Force
    Get-Item -LiteralPath $destination
} finally {
    foreach ($object in $record, $view, $summary, $database, $installer) {
        if ($null -ne $object) { [void][Runtime.InteropServices.Marshal]::FinalReleaseComObject($object) }
    }
    $resolvedStage = (Resolve-Path -LiteralPath $stage).Path
    if ((Split-Path $resolvedStage -Parent) -eq $PSScriptRoot -and (Split-Path $resolvedStage -Leaf) -eq ".msi-$buildId") {
        Remove-Item -LiteralPath $resolvedStage -Recurse -Force
    }
}
