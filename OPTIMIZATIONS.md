# Optimizaciones (build `v0.1.20-opt7`)

Fork optimizado basado en [`zwaetschge/assassins-creed-2-android`](https://github.com/zwaetschge/assassins-creed-2-android) (licencia **MIT** conservada en `LICENSE` y `THIRD_PARTY_NOTICES.md`).

> **Importante:** este repositorio y el APK **no incluyen archivos del juego original**. Necesitás tus propios archivos legítimos de Assassin's Creed II.

## Cambios incluidos en `opt7`
- **`runtime/src/core.c`:** `IC_CACHE_BITS=12`, hash Fibonacci desplazado (`>> 12` / `>> (32-IC_CACHE_BITS)`), `g_disp_hash` `1.5x` (8 MB) y fast-path atómico `g_disp_ready`.
- **`gfx/d3d9/d3d9_bridge.cpp`:** `dipYieldCounter` ajustado a `16383u`.
- **`gfx/d3d9/d3d9_glue.cpp`:** muestreo de `ft_now()` 1 de cada 16 llamadas en `d3d_account()`.
- **`runtime/src/thread.c`:** ajustes de perfilado/hilos.
- **Reescritura nativa en C (`gen/`):** `sub_01AF1F70` (test AABB vs plano frustum, `5% → 1%`) y `sub_015DD220` (comparación bit a bit de 16 bytes, `3% → 0%`).
- **Compilación ARMv8.4-A:** 733 archivos `gen/*.c` subidos de `-O1` a `-O2 -march=armv8.4-a` y DXVK/runtime en `-march=armv8.4-a`.

## Pruebas medidas (`POCO F8 Ultra`, Android 17, `Turnip v27`)
- Resolución nativa (`2608×1200`), `gfx=ingame`, `fps=60`.
- Audio Bluetooth: **limpio (`DirectSound underruns=0`)**.
- Multitudes densas (20k–26k llamadas D3D9/frame): **~14.0–16.4 fps estables** (`Present` `0.8–1.2 ms`, `lock wait` `20.7–22.9 ms`).
