param([Parameter(Mandatory)][string]$Ejecutable)

$ErrorActionPreference = 'Stop'
$datos = [IO.File]::ReadAllBytes((Get-Item -LiteralPath $Ejecutable).FullName)
$rutas = @($PSScriptRoot, $env:USERPROFILE) | Where-Object { $_ }
foreach ($texto in @(
    [Text.Encoding]::UTF8.GetString($datos)
    [Text.Encoding]::Unicode.GetString($datos)
    [Text.Encoding]::Unicode.GetString($datos, 1, $datos.Length - 1)
)) {
    $normalizado = $texto.Replace('/', '\')
    foreach ($ruta in $rutas) {
        if ($normalizado.IndexOf($ruta + '\', [StringComparison]::OrdinalIgnoreCase) -ge 0) {
            throw 'El ejecutable contiene una ruta privada de compilación o del perfil de usuario.'
        }
    }
}
