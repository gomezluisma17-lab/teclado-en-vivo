// Marca de la compilación: Selah Keys (iglesia) o Sonuskey (proyectos personales).
// Misma app; cambian el nombre, la carpeta de datos y la interfaz. Los presets de capa se comparten.
#pragma once

#if TEV_SONUSKEY
 #define TEV_APP_NAME     "Sonuskey"
 #define TEV_DATA_FOLDER  "Sonuskey"
 #define TEV_WINDOW_BG    0xff09080f
#else
 #define TEV_APP_NAME     "Selah Keys"
 #define TEV_DATA_FOLDER  "TecladoEnVivo"
 #define TEV_WINDOW_BG    0xff0b0b0c
#endif

// Carpeta compartida por las dos apps (biblioteca de presets de capa)
#define TEV_SHARED_FOLDER "TecladoEnVivo"
