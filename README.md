# Batería inalámbrica

Consulta la batería de tus dispositivos junto al reloj de Windows 11. El icono muestra por defecto el porcentaje más bajo. En **Ajustes** puedes elegir qué dispositivo ver y configurar los avisos de cada uno.

![Panel de Batería inalámbrica 1.8.0 con el botón de actualización y la antigüedad de la lectura](Vista-monitor-1.8.0.png)

## Instalación en Windows x64

[Descargar Batería inalámbrica 1.8.0 para Windows x64](https://github.com/afpgij/bluethoot-bat/raw/refs/heads/main/instalador/BateriaBluetooth-1.8.0.msi)

Si ya usas el monitor, pulsa **Salir** antes de actualizar. Ejecuta el MSI y abre **Batería inalámbrica** desde el Escritorio o el menú Inicio. Si el icono queda oculto, arrástralo desde la flecha de la bandeja hasta el reloj.

El MSI se distribuye sin firma digital. Su SHA-256 es `47A9ABBB6D1AD26C73FB14B0D3FFF5F329AB05EF3379E4828A879689323213CA`.

## Actualización automática en la versión 1.8.0

Haz clic en el icono para abrir el panel. Junto a la flecha circular verás cuánto tiempo ha pasado desde la última lectura. Pulsa la flecha para consultar la batería al momento. Si una aplicación bloquea temporalmente la lectura, el monitor conserva el último porcentaje disponible en memoria e indica su antigüedad.

| Estado | Intervalo habitual |
|---|---:|
| Uso normal o auriculares desconectados del receptor | 30 s |
| En batería, del 10 % al 24 % | 15 s |
| En batería, por debajo del 10 % | 10 s |
| Cargando | 15 s |
| Carga completa con el cable conectado | 60 s |

Con varios dispositivos se usa el intervalo más corto. El monitor también consulta el estado al abrir el menú, cuando Windows detecta una conexión o desconexión y al reanudar el PC. Si el receptor deja de responder, el monitor espacia los reintentos.

## Ajustes y avisos

- En **Ajustes** puedes seleccionar un dispositivo para la bandeja o volver al modo automático. Si el dispositivo elegido no tiene lectura, se muestra el nivel disponible más bajo.
- El umbral de batería baja empieza en **25 %** y se puede ajustar del 1 al 100 % por dispositivo. Por debajo del umbral, el porcentaje de la bandeja se vuelve rojo. El aviso es silencioso y se reactiva cuando el nivel se recupera.
- En los HyperX se omite el aviso de batería baja mientras cargan. Cuando pasan de cargando a carga completa, recibes un aviso silencioso.
- Activa **Iniciar con Windows** para tu cuenta desde el panel o el menú del botón derecho. Esc cierra el panel y **Salir** detiene el monitor.

## Compatibilidad

- **Bluetooth clásico y LE**. El porcentaje depende de los datos que el dispositivo y su controlador faciliten a Windows.
- **HyperX Cloud III S Wireless**. El monitor consulta el receptor USB de 2,4 GHz con identificador `03F0:06BE`. Distingue si los auriculares están desconectados aunque el receptor siga conectado al PC. Muestra un rayo durante la carga y un enchufe cuando se completa con el cable conectado. Consulta las referencias sobre el [protocolo HID](https://github.com/HeyOkay/HaloBattery/pull/123/files) y el [estado del enlace inalámbrico](https://github.com/platorp/HyperX-Cloud-III-3-S-Audio-Switcher#how-it-works).

## Compilar y generar el instalador

Usa PowerShell 7 en Windows x64 con Visual Studio 2022 Build Tools, MSVC para x64 y el SDK de Windows con C++/WinRT y el compilador de recursos. Desde la raíz del repositorio ejecuta

```powershell
.\CompilarNativo.ps1
.\BateriaBluetooth.exe --comprobar | Out-Host
.\Empaquetar.ps1
```

El segundo comando muestra una lectura puntual de los dispositivos. Los scripts generan el ejecutable y el MSI en la raíz. La versión procede de `BateriaBluetooth.rc`. Para distribuir una actualización, aumenta la versión de ese archivo antes de compilar.

Desde la versión 1.5.1, la compilación y el empaquetado se detienen si detectan en el ejecutable la ruta del proyecto o del perfil de usuario.
