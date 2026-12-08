T1HAA Graphics Boost v1.0.5 - STRONG PC PRESET
================================================
Developer : tx14
GitHub    : https://github.com/tx-14
Discord   : https://discord.gg/gXu2uyXFx

THIS PACKAGE: free_boost-v1.0.5-x64-OpenGL-StrongPC-DiscreteGPU.zip
Contains the SAME x64 dinput8.dll as free_boost-v1.0.5-x64-OpenGL-Standard-Bluestacks5.zip - only the
bundled tx14Graphico.ini differs (quality-first preset).

TARGET HARDWARE:
  * Discrete GPU with >= 4 GB VRAM (or a strong recent iGPU)
  * 16 GB RAM or more, fast CPU
  * 64-bit Windows + 64-bit emulator (e.g. BlueStacks 5 Pie64)

STRONG PRESET VALUES (graphics section):
  Bias=1.0  BiasLarge=1.5  LargeTexSize=1024  MinTexSize=256  UIBias=0.0
  DisableMsaaClamp=0  DisableMultisample=0  DisableAniso=0
  CheapMips=0  DisableDither=0  DisableSmoothing=0
  DisableFog=0  DisableLighting=0
Input stabilizer and network trim keep the standard defaults
(Smooth=0.03, NoDelay=1, TimerRes=1).

Result: near-original texture sharpness and full MSAA/aniso quality
are kept; you keep only the input/network benefits. On weaker devices
use the standard free_boost-v1.0.5-x64-OpenGL-Standard-Bluestacks5.zip instead.

Install: close the emulator, copy dinput8.dll + tx14Graphico.ini next
to the 64-bit emulator .exe, then start it. Log: XAdyoGraphico.log.
