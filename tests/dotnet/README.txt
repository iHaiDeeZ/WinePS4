WinePS4's tests for .NET (Wine Mono), XNA games (FNA) and web views (wine-gecko).
Every test writes what it saw to /data/WinePS4/dotnet-tests.log.

dotnet-console.exe       the .NET runtime and its JIT, 64-bit: 20 checks, ends with "ALL PASSED"
dotnet-console32.exe     the same, 32-bit
dotnet-winforms.exe      a WinForms window: buttons, lists, a grid, a panel drawn with GDI+
dotnet-webbrowser.exe    a WinForms window with a WebBrowser control (64-bit wine-gecko)
dotnet-webbrowser32.exe  the same, 32-bit (32-bit wine-gecko)
browser.exe              the WebBrowser control in a plain Windows program, no .NET
xna.exe                  a small XNA 4 game, 32-bit as XNA games are; FNA picks the graphics driver
xna-d3d11.exe            the same on Direct3D 11 (DXVK)
xna-vulkan.exe           the same on Vulkan (SDL GPU)
xna-opengl.exe           the same on OpenGL
xna64.exe                the XNA game, 64-bit

In the XNA game: Cross plays a tone, the left stick pushes the squares, Share ends it (it ends by itself
after 2 minutes).
