T1HAA Graphics Boost v1.0.5 - 32-BIT (x86) BUILD
=================================================
Developer : tx14
GitHub    : https://github.com/tx-14
Discord   : https://discord.gg/gXu2uyXFx

THIS PACKAGE: free_boost-v1.0.5-x86-32bit-OpenGL-Standard.zip
Contains a genuine 32-bit (x86) dinput8.dll - same features as the x64 build.

USE ONLY WITH:
  * 32-bit (x86) applications, e.g. 32-bit BlueStacks / 32-bit emulators
  * on 64-bit Windows (runs under WOW64) or 32-bit Windows

WARNING - WRONG ARCHITECTURE BREAKS LAUNCH:
  * NEVER place the x64 dinput8.dll next to a 32-bit .exe.
  * NEVER place this x86 dinput8.dll next to a 64-bit .exe
    (your main BlueStacks 5 Pie64 is 64-bit - use free_boost-v1.0.5-x64-OpenGL-Standard-Bluestacks5.zip there).
  Wrong architecture => the app fails to start with error 0xc000007b.
  If that happens, close the app and remove/replace the DLL with the
  correct architecture build.

Install: copy dinput8.dll + tx14Graphico.ini next to the 32-bit .exe,
then start the app. Log: XAdyoGraphico.log next to the DLL.

Verified: PE32 (i386) binary, version info 1.0.5.0, 32-bit WGL test
(bias tiers, MSAA clamp 4->1, TCP_NODELAY) PASS on WOW64.
