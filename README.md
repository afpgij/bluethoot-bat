# Batería inalámbrica

Consulta la batería de tus dispositivos desde el área de notificación de Windows 11. El icono muestra el porcentaje más bajo y se actualiza cada minuto.

![Panel de Batería inalámbrica](Vista-monitor-1.5.0.png)

## Instalación en Windows x64

[Descargar Batería inalámbrica 1.6.0 para Windows x64](https://github.com/afpgij/bluethoot-bat/raw/refs/heads/main/instalador/BateriaBluetooth-1.6.0.msi)

Ejecuta el MSI y abre **Batería inalámbrica** desde el Escritorio o el menú Inicio. Si el icono queda oculto, arrástralo desde la flecha de la bandeja hasta el reloj.

- Haz clic en el icono para ver los dispositivos, actualizar la lectura o activar **Iniciar con Windows** para tu cuenta.
- Usa el botón derecho para acceder al menú rápido. Esc cierra el panel y **Salir** detiene el monitor.
- Si la batería baja del **25 %**, el número de la bandeja se vuelve rojo y Windows recibe un aviso silencioso. Durante la sesión, el monitor vuelve a avisar para ese dispositivo cuando recupera al menos el 25 % y baja de nuevo.
- Si una consulta falla, el panel indica la antigüedad de la última lectura disponible mientras el dispositivo siga detectado. El historial se guarda en memoria durante la sesión.

El MSI se distribuye sin firma digital. Su SHA-256 es `5073364359DDED5C3A8A490C4042F366170787F91316DCE434F02B2CE5433D4E`.

## Compatibilidad

- **Bluetooth clásico y LE**. El porcentaje depende de los datos que el dispositivo y su controlador faciliten a Windows.
- **HyperX Cloud III S Wireless**. El monitor consulta el receptor USB de 2,4 GHz con identificador `03F0:06BE`. Muestra un rayo durante la carga y un enchufe cuando se completa con el cable conectado. [Referencia del protocolo HID](https://github.com/HeyOkay/HaloBattery/pull/123/files)

## Compilar y generar el instalador

Usa PowerShell 7 en Windows x64 con Visual Studio 2022 Build Tools, MSVC para x64 y el SDK de Windows con C++/WinRT y el compilador de recursos. Desde la raíz del repositorio ejecuta

```powershell
.\CompilarNativo.ps1
.\BateriaBluetooth.exe --comprobar | Out-Host
.\Empaquetar.ps1
```

El segundo comando muestra una lectura puntual de los dispositivos. Los scripts generan el ejecutable y el MSI en la raíz. La versión procede de `BateriaBluetooth.rc`. Para distribuir una actualización, aumenta la versión de ese archivo antes de compilar.

Desde la versión 1.5.1, la compilación y el empaquetado se detienen si detectan en el ejecutable la ruta del proyecto o del perfil de usuario.
