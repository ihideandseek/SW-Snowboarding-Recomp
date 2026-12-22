Shaun White Snowboarding (Xbox 360) - PC recompilation, setup package

This package contains no game files and no game program. It builds the game on your PC from your own
Xbox 360 disc image (.iso) of Shaun White Snowboarding: the retail disc or the Target Limited Edition disc
(title ID 5553081E, no title update).

With RecompLauncher: install, give it your disc image on the setup screen, wait for the build, press Play.
By hand:  Prepare.cmd -Iso:D:\path\shaunwhite.iso     then     Play.cmd

Needs: Windows 10/11 x64, a CPU with AVX2, about 15 GB free and an internet connection. First setup took
9 minutes on the test PC (16 threads); a slower PC takes longer. Linux and Proton are untested.
The build tools (Git, CMake, Ninja, Python, Visual Studio 2022 Build Tools with C++, LLVM/clang 20
or newer) are installed for you when they are missing: tick "Build tools" on the setup screen, or add
-AcceptVsLicense by hand, and approve the one Windows administrator prompt. Ticking it accepts Microsoft's
Visual Studio license terms.

In game: Start + Back, both sticks, or F9 opens the recomp menu (graphics, frame rate, sound, controls, cheats).
Saves are in userdata, with automatic backups in %LOCALAPPDATA%\SWSBR\save-backups.
If setup fails, the reason is in install.log in this folder.
