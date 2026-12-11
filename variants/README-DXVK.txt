Ryvo Tool v1.1.10 - DIRECTX / VULKAN MODES PACKAGE
==============================================================
Developer : tx14
GitHub    : https://github.com/tx-14
Discord   : https://discord.gg/gXu2uyXFx

THIS PACKAGE: ryvo-tool-v1.1.10-x64-DirectX-Vulkan-InputNetwork.zip
Contains the SAME x64 dinput8.dll as ryvo-tool-v1.1.10-x64-OpenGL-Standard-Bluestacks5.zip.

IMPORTANT CLARIFICATION - READ BEFORE USE:
This mod's graphics features hook the OpenGL API. In an emulator's
DirectX or Vulkan renderer mode the game is NOT rendered through
OpenGL, so the graphics features (LOD bias tiers, MSAA clamp, aniso
clamp, mip downgrade, dither/smoothing blocks) stay INACTIVE in those
modes. The DLL still loads safely (it forwards dinput8 normally) and
the renderer-independent features DO work in every mode:
  * mouse input stabilizer (deadzone / EMA smoothing / snap)
  * network trim (TCP_NODELAY attempt + 1ms timer; opt-in via the GUI
    Ping toggle or [network] Enabled=1 - shipped disabled)
  * live counters in XAdyoGraphico.log (stats:/input:/net: lines)

For the full graphics benefit use an OpenGL renderer mode
(BlueStacks: Graphics settings -> Renderer: OpenGL / AGA).

Install: close the emulator, copy dinput8.dll + tx14Graphico.ini next
to the 64-bit emulator .exe (e.g. HD-Player.exe), then start it.
Architecture: 64-bit Windows + 64-bit app ONLY (see the x86 package
for 32-bit apps).
