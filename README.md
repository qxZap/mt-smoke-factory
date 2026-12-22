<p align="center">
  <img src=".github/hero.png" alt="Smoke Factory" width="100%">
</p>

# Smoke Factory

Plugin to cause more tire smoke.

Burnouts and drifts leave a real cloud: tire smoke lasts longer, spreads wider and rises.

Dust off dirt and snow is thicker and hangs where you drove.

Settings: `Binaries\Win64\plugins\smoke_factory.ini`. `[Smoke]`: `StartTemp` (200) and `FullTemp` (260), the tyre temperature in °C where smoke
starts and where it is thickest, `LifetimeScale`, `SizeScale`, `RiseSpeed`, `DragScale`, `InheritScale`, `LowEffects`. `[Dust]`: `LifetimeScale`,
`SizeScale`, `PuffScale`, `DensityScale`, `VelocityScale`, `VelocityCap`, `DragScale`, `Hold`. Purely visual and local.

Works on Motor Town 0.7.21. The released download also has the pak `qxZap_SmokeFactory_P` (the wheel effects, snow dust included).

## Install

Needs [Plugin Loader](https://github.com/qxZap/mt-plugin-loader) (`version.dll`) in
`MotorTown\Binaries\Win64\`. Put `mt_plugin_SmokeFactory.dll` in `MotorTown\Binaries\Win64\plugins\`.

## Build

`build.bat` (MSVC 2022, x64) writes `out\mt_plugin_SmokeFactory.dll`.
