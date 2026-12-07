# Teclado en Vivo

Rack de directo para teclistas de alabanza, para Windows. Una sola pantalla al estilo de un concierto de MainStage: 6 capas con plugins VST3 (Kontakt, Nexus…) o entradas de audio, pad ambiental, 2 buses de efectos, loops, canciones con partes y control total por MIDI (Alesis V49 y TouchOSC).

## Qué hace (versión 2.0)

- **Audio nativo** con ASIO, WASAPI o DirectSound: tamaño de buffer, frecuencia, entradas y salidas desde *Ajustes → Configurar audio*.
- **Plugins VST3** por capa (instrumentos) y en los buses FX A/B (efectos), con su ventana propia. VST2 no se incluye: Steinberg lo descontinuó y Kontakt 7 / Nexus 4 vienen en VST3.
- **Entrada de audio en cualquier capa**: un piano externo o una voz pasan por el mismo canal y efectos.
- **Canal nativo en cada capa**: utility (ganancia, paneo, fase, mono), EQ de 3 bandas con low cut y high cut, compresor, limitador, envíos a FX A y FX B, y salida directa opcional a otro par de salidas.
- **FX A / FX B**: reverb y delay internos (el delay sigue el tempo) o cualquier plugin de efectos.
- **Pad ambiental**: 12 tonalidades que tocan acordes sostenidos (octavas, quintas o sus2) en un sonido de pad que tú eliges.
- **8 loops** (WAV/MP3/FLAC) con entrada cuantizada al tiempo o compás, y metrónomo con salida propia para los audífonos.
- **Canciones con partes** (intro, verso, coro…): cada parte guarda la mezcla completa y se cambia al instante.
- **Personalización**: nombres y colores de capas, qué hace cada botón de canal, qué controla cada una de las 8 perillas superiores.
- **MIDI**: aprendizaje con clic (botón *Asignar*), mapa fijo en el canal 16 para TouchOSC y retorno de MIDI para que TouchOSC muestre el estado real.

## Instalar

Descarga el instalador de la sección **Releases** (o de la última ejecución en **Actions → Compilar para Windows → Artifacts**) y ejecútalo. Si Windows muestra “Windows protegió su PC”, pulsa *Más información → Ejecutar de todas formas* (el programa no tiene firma digital de empresa).

Primer uso: *Ajustes → Configurar audio* (elige ASIO y tu interfaz) → *Escanear plugins VST3* → toca “Elegir sonido” en una capa.

## Compilar

Se compila solo en GitHub Actions al subir cambios a `main`. Para publicar una versión: crea una etiqueta `v2.0.1` y súbela; la acción crea el Release con el instalador.

Localmente (Windows, Visual Studio 2022, CMake ≥ 3.22):

```
nuget install Microsoft.Web.WebView2 -Version 1.0.1901.177 -OutputDirectory C:\nuget
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DASIO_SDK_DIR=C:\asiosdk -DJUCE_WEBVIEW2_PACKAGE_LOCATION=C:\nuget
cmake --build build --config Release
```

## Licencia

Usa JUCE (AGPLv3), el SDK de VST3 (MIT) y el SDK de ASIO de Steinberg bajo su opción GPLv3; por eso este proyecto se distribuye bajo **GNU AGPLv3**. ASIO es una marca de Steinberg Media Technologies GmbH.
