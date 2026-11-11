# Loader (menu look)

The window is drawn in the look of the menu: dark panels, cards, crimson accent, pill toggles, tabs (Loader / Settings / Info).
No extra DLLs (Siticone is gone). Open `Loader.csproj` in Visual Studio (.NET Framework 4.7.2) and build.

Edit the constants at the top of `Loader/Loader.cs`:
- `Product`, `UserName`, `DaysLeft` - the texts in the header
- `DllUrl` - direct download link of the dll
- `DllName`, `DllFolder` - where it is saved before the injection
- `TimeToWait` - ms to wait for the game after it is started

## Logo
Put your logo as `logo.png` (square, transparent PNG) next to `Loader.csproj` and build: it is embedded and drawn in the header and the main card. Without it a drawn mark is used. A `logo.png` next to the exe is also picked up.

## Your DLL inside the exe
Put your dll as `fatality.dll` next to `Loader.csproj` and build: it is embedded, and Load writes it to `DllFolder` + `DllName`.dll and injects it (no download). Without `fatality.dll` the loader downloads `DllUrl` as before.
