param([string]$Salida = (Join-Path $PSScriptRoot 'BateriaBluetooth.exe'))

$ErrorActionPreference = 'Stop'
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$installation = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$installation) { throw 'No se encontraron las herramientas de compilación MSVC.' }

$developerCommand = Join-Path $installation 'Common7\Tools\VsDevCmd.bat'
# MSVC incluye el nombre de origen en los diagnósticos de C++/WinRT.
$source = 'BateriaBluetooth.cpp'
$resources = Join-Path $PSScriptRoot 'BateriaBluetooth.rc'
$output = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Salida)
$object = [IO.Path]::ChangeExtension($output, '.obj')
$resourceObject = [IO.Path]::ChangeExtension($output, '.res')
$command = 'call "{0}" -no_logo -arch=amd64 -host_arch=amd64 && rc /nologo /c 65001 /i "{1}" /fo "{2}" "{3}" && cl /nologo /std:c++20 /O2 /MT /EHsc /utf-8 /W4 /DNDEBUG /DUNICODE /D_UNICODE /Fe:"{4}" /Fo:"{5}" "{6}" "{2}" /link /MANIFEST:EMBED /SUBSYSTEM:WINDOWS windowsapp.lib user32.lib gdi32.lib shell32.lib advapi32.lib ole32.lib' -f $developerCommand, $PSScriptRoot, $resourceObject, $resources, $output, $object, $source
try {
    Push-Location -LiteralPath $PSScriptRoot
    try { & $env:ComSpec /d /c $command } finally { Pop-Location }
    if ($LASTEXITCODE -ne 0) { throw "Error de MSVC ($LASTEXITCODE)." }
    & "$PSScriptRoot\VerificarRutas.ps1" -Ejecutable $output
} finally {
    if (Test-Path -LiteralPath $object) { Remove-Item -LiteralPath $object }
    if (Test-Path -LiteralPath $resourceObject) { Remove-Item -LiteralPath $resourceObject }
}
Get-Item -LiteralPath $output
