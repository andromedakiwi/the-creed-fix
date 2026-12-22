# The Creed – technical notes

Reverse-engineering notes behind the unofficial patch. All addresses refer to **`Creed.exe` v1.6 build 160** (6 Jan 1999, MD5 `746DFE681C5B157DBD53C3CD18D336C5`, image base `0x00400000`, `.text` file offset = VA − `0x00400C00`).

Tools used: DxWnd logs, Windows Error Reporting minidumps, Task Manager full dumps, Python (`pefile`, `capstone`, `keystone`, `minidump`).

## Patch architecture (v2.0)

Patch v1.0–v1.5 wrote every change into `Creed.exe` (code caves in the zero padding at the end of `.text`, strings in the `.rdata` slack). That meant distributing a modified copyrighted executable, and its new, unsigned hash was often blocked by Windows 11 Smart App Control.

Since v2.0 the original `Creed.exe` is untouched. `Creed.exe` imports `DINPUT.dll` (only `DirectInputCreateA`), and Windows loads a `dinput.dll` from the application folder before the system one. `src/creedfix/creedfix.c` builds such a proxy:

- **DllMain** checks the main module: base `0x00400000` (the exe has no relocations), PE `TimeDateStamp` `0x3692CA5C`, and the original bytes at every patch site. Only if everything matches are the sites patched – all or nothing – with `VirtualProtect` + `FlushInstructionCache`. Each change is logged to `creedfix.log`; a v1.x executable is detected and reported with a message box on the first `DirectInputCreateA`.
- **Hooks** are 5-byte `jmp` to functions in the DLL (rel32 computed at runtime, so the DLL can load anywhere). Stubs that must preserve the game's registers are `naked` functions with inline assembly and return to the game with `push addr / ret`; the CD search and music volume are plain C (`cd_find`, `music_volume`), the CD search falling back to the original code through a trampoline (`sub esp, 0x20C` + continue at `0x00405CF6`).
- **Data** that v1.x kept in spare file space now lives in the DLL (e.g. the WM_ACTIVATEAPP flag `g_inactive`, previously `0x004F8F00`). The No-CD root is now the absolute `<game folder>\cd1\` / `cd2\`.
- The **Configuration label** is renamed by patching the in-memory resource (same UTF-16 length).
- **DirectInput** calls are forwarded to the system `dinput.dll` (`GetSystemDirectory`, i.e. `SysWOW64`), loaded lazily on the first call rather than inside DllMain.

The sections below describe each bug and fix with the game addresses; where they mention cave addresses or file offsets, those refer to the v1.x on-disk patch (`tools/legacy/`).

## The game at a glance

- `Creed.exe` is the game, `AGOS.exe` a separate tool (no DirectDraw).
- Two builds on the CD share the **same** `Creed.exe`:
  - *Non-Accelerated*: `Data\Scene8.cus`, DirectDraw 640×480×8 (palette) + Direct3D **Ramp** device.
  - *Hardware Accelerated*: `Data\Scene16.cus`, Direct3D **HAL**, 16-bit.
- Two CDs: *Main* (volume `CREED_MAIN`, `Data\data.v00` + CD-Audio tracks 2–19) and *Data* (volume `CREED_DATA`, `Data\Data.v01-v03`, scene files).

## 1. Black menu background and cursor trails

**Symptom:** menu buttons visible, background black, the mouse leaves a trail.

**Evidence (DxWnd log):** ~5,550 × `IDirectDrawSurface::BltFast ... ERROR DDERR_UNSUPPORTED`, all with the same source surface – a 640×480 buffer the game composes every screen into, then copies to the back buffer.

**Cause:** at VA `0x00406D0E` the buffer is created with

```
mov dword ptr [esp+0x84], 0x1800     ; ddsCaps = SYSTEMMEMORY | TEXTURE
```

Windows 98 DirectDraw tolerated blitting a texture surface to the back buffer; modern implementations reject it. The surface is stored in `[0x4F69C0]` and only ever used with Lock/Unlock/BltFast/SetPalette/Restore – never as a Direct3D texture – so the `TEXTURE` cap is unnecessary. The cursor trail has the same cause: the game erases the cursor by restoring background pixels from this buffer.

**Fix:** caps → `0x2840` (`OFFSCREENPLAIN | SYSTEMMEMORY | 3DDEVICE`; `3DDEVICE` because a Z-buffer is attached to it). File offset `0x06115`.

## 2. "Non-Accelerated scene data not found"

**Cause:** at start-up (`0x0043C5B2`) the game opens `HKEY_CLASSES_ROOT\The Creed` and reads `Scene8`, `Scene16`, `InstallType`, `InstallDir`, `Password`, `LockCode`. Only if `Scene16` exists does it set `[0x4F7234] = 1`. At `0x0043C852`, if that flag is not 1 the device is forced to *Software Only*, so the accelerated install looks for `Scene8.cus` and fails. The key was written by the original setup, which does not run on modern Windows.

`InstallType == "MAXIMUM"` sets `[0x4F5368] = 1` (everything on disk), otherwise 2.

**Fix (v1.2):** `0x0043C7D1` (the point both registry paths reach, before the launcher dialog) → `jmp 0x00488384` (v1.4 address):

```
mov dword ptr [0x4F7234], 1      ; accelerated scene data installed
mov byte  ptr [0x4F5368], 1      ; full install
mov ecx, dword ptr [esp+0x24]    ; replaced instructions
push 0x80
jmp 0x0043C7DA
```

The default scene path (`data/scene16.cus`, relative to the game folder) is already set at `0x0043C57A`. (v1.0/v1.1 wrote the registry key instead.)

## 3. Crash a few seconds into gameplay (original bug)

**Evidence (minidump):** `EXCEPTION_ACCESS_VIOLATION` reading `0x0B45DBAA` at `0x00425880` (`rep movsd`). The function locks the background Z-buffer `[0x4F69C4]` and the back buffer's Z-buffer `[0x4F69BC]` and copies 16-bit depth row by row for each rectangle in the dirty list at `0x004B689C` (`left, top, right, bottom`, count in `0x004B6898`).

Rectangle list at the time of the crash (surfaces are 640×480, pitch `0x500`):

```
(-159,272)-(0,331)   (853,593)-(917,704)  <- crashing one   (771,661)-(895,788) ...
```

There is no clipping, so anything near or off screen reads/writes outside the buffer. Windows 98 usually survived the stray accesses.

**Same cause, visible symptom – trails at the screen edges:** the function that consumes the list, `0x00425670`, first restores the background of every rectangle from the *previous* frame's list (`0x004B9470`, a copy of `0x004B689C`) with `BltFast(back, left, top, background, &rect)`. A rectangle that sticks out of the screen makes `BltFast` fail with `DDERR_INVALIDRECT` for the whole rectangle, so the cursor or a character leaves a trail along the edges until the scene is redrawn.

**Fix (v1.4):** the function entry `0x00425670` → `jmp 0x004882D0` (CLIP cave), which clips every rectangle of `0x004B689C` in place before anything uses it, then runs the replaced instructions:

```
movzx ecx, word [0x4B6898] ; edx = 0x4B689C ; eax = 0
loop: left  = max(left, 0)    top    = max(top, 0)
      right = min(right, 640) bottom = min(bottom, 480)
      edx += 16 ; dec ecx
mov eax, [0x4F6EEC] ; sub esp, 0xEC ; jmp 0x0042567B
```

Both the colour restore and the depth copy then work on valid rectangles; empty ones are skipped by the original `right > left` / `bottom > top` checks (the depth copy) or rejected harmlessly (`BltFast`). v1.0–v1.3 clipped only inside the depth-copy loop (`0x004257FB` → cave), which fixed the crash but not the trails.

The code caves live in the zero padding at the end of `.text`; its `VirtualSize` is raised from `0x872C6` to `0x87400` (PE header, file offset `0x180`) so the padding is mapped.

## 3b. Corpses exploding when a save is loaded (original bug)

**Symptom:** *Retrieval* right after starting the game: an explosion and the player's death scream, or a crash while the faction status screen is still showing. Choosing *Last saved* afterwards loads the same file without trouble.

**Cause:** when a scene is entered, `0x00428BF0` updates every actor once (`0x00440720`). The loop has two versions, chosen at `0x004299CD` by the byte `[0x48C8F0]`:

- `0xFF`, its initial value, so only the first scene of the session: all actors, dead ones included (`0x004299D6`);
- anything else: only actors whose class (`+0x19C`) is not 0 (`0x004299F6`).

A dead actor has class 0. The table at `0x004B5CE0` (30 bytes per class) gives class 0 the same kind as vehicles, so a corpse whose damage (`+0x11C`) is above 1.0 is handled at `0x004414CA` as a vehicle that has just been destroyed: it explodes and hurts everything around it. A corpse that does not explode runs its AI instead, and with no vehicle (`+0xC9` = `0xFF`) `0x00449398` reads outside the vehicle table and can crash.

**Evidence:** a save with the player at 0.965 damage and two corpses within 5 units went to 1.635 (dead) on the first load, from two blasts owned by those corpses (`0x0041A5F1`), and stayed at 0.965 on *Last saved*.

**Fix:** `0x004299D4` `jne` → `jmp`, so the first load uses the second loop like every later one. The save itself is fine and needs no change.

## 3c. Freeze on *Assassinate Government Official* (original bug)

**Symptom:** in the Order mission *Assassinate Government Official* (index 162 in `Scene.mis`, thread 23) the game stops responding as soon as shooting starts. RudiRealms reported it in issue #1.

**Evidence:** reproduced in Wine by loading the mission directly and opening fire next to the crowd. The main thread never leaves the loop at `0x00415DEA`, which counts the steps of a finished path by following each node's parent pointer (`+0x10`). The path of a fleeing civilian contained two nodes that were each other's parent:

```
node 730 (-42.75, -78.85)  g = 4711.0  parent = 731
node 731 (-43.25, -78.25)  g = 4711.0  parent = 730
```

**Cause:** the path finder (`0x00415C00`, A* in `0x00415FB0`-`0x00416958`) uses the squared distance between waypoints as step cost (`0x00416300`), but cuts the accumulated cost to a whole number with `_ftol` (`0x00480800`) when it opens a node (`0x004164F0`) and when it passes a shorter route on to its neighbours (`0x004167AE`). A step that costs less than 1 can therefore be free, or even lower the total, so a node can be given one of its own descendants as parent. Of the 991 pedestrian waypoints, 730 and 731 are the only linked pair that close (cost 0.61).

**Fix:** the cost stays a `float`. The two `_ftol` calls become `fstp` into the same register or stack slot, and the four `fild qword` that read the value back become `fld dword`. The instructions have the same sizes, so nothing moves.

| Address | Original | Patched |
|---|---|---|
| `0x004164F0` | `call _ftol; push esi; mov ebp, eax` | `push ecx; fstp dword [esp]; pop ebp; push esi; nop; nop` |
| `0x00416532`, `0x0041659A`, `0x004165EA` | `fild qword [esp+x]` | `fld dword [esp+x]` |
| `0x004167AE` | `call _ftol; mov [esp+0x10], eax` | `fstp dword [esp+0x10]` + 5 `nop` |
| `0x004167E9` | `fild qword [esp+0x18]` | `fld dword [esp+0x18]` |

**Check, all routes:** the game's own path finder code was run outside the game, before and after the patch, for all 982,081 pairs of pedestrian waypoints:

| | Circular paths | Missing paths |
|---|---|---|
| Original | 295 | 0 |
| Patched | 0 | 0 |

The 295 circular paths come from only 5 start waypoints, at (146, 121), (161.5, 136.5), (151.5, 129.5), (141.5, 119.8) and (117.5, 89.5), each with the same number of goals (59). The first four are in or next to the square where this mission's crowd stands, which explains why the freeze shows up here. Other missions have more characters (up to 100, against 60), so the number of characters is not the cause.

**Check, in the game (Wine):** the mission was loaded directly (not through the campaign) with an invincible player. Without the patch the game froze in both runs, about a second after the first shots. With it, three runs of 40 seconds went on normally with some 30 characters killed; in one of them the target himself was shot dead.

## 4. No-CD

**CD check:** `0x00405CF0` enumerates drives (`GetLogicalDriveStringsA`, `GetDriveTypeA == DRIVE_CDROM`, `GetVolumeInformationA`) and accepts `CREED_MAIN` when `[0x4F5368] == 1` or `CREED_DATA` when it is 2; the root is stored in `0x004F5268`. Wrappers at `0x00405B70` / `0x00428C8C` show *"Please insert the CD"* (Retry/Cancel). The root is only used as `"%sData\data.v00"` (`0x00408388`, `0x0040BEF7`, `0x0040E9FE`; disc 2 code swaps the extension to `.v01-.v03`). No copy protection is involved.

**Fix (hybrid, v1.2):** `0x00405CF0` → `jmp 0x00488328` (v1.4 address):

```
mov edx, "cd1\Data\data.v00"
cmp byte ptr [0x4F5368], 2 / jne
mov edx, "cd2\Data\Data.v01"
push edx                                   ; keep the path on the stack: edx is volatile
CreateFileA(edx, GENERIC_READ, FILE_SHARE_READ, 0, OPEN_EXISTING, 0x80, 0)
cmp eax, -1 / je nofiles
CloseHandle(eax) ; pop edx
copy the first 4 bytes ("cd1\" / "cd2\") to 0x4F5268, terminate, return 1
nofiles: pop edx ; sub esp, 0x20C ; jmp 0x00405CF6   ; original drive search
```

## 5. CD music

`0x00431A80` opens MCI `cdaudio`, sets `MCI_FORMAT_TMSF`; `0x00431B20` plays from track *n+1* to *n+2* with `MCI_NOTIFY`. Disabled when the requested disc is 2. ogg-winmm (a `winmm.dll` wrapper) answers these calls and plays `Music\TrackNN.ogg`.

**Music volume (v1.5):** the slider calls `0x00431BB0(vol)` (`vol` 0..`0xFFFF`; callers `0x0040C51F`, `0x0040C6EE`, default `0xCCCC` at `0x0040CA90`). It used `mixerOpen` / `mixerGetLineInfoA` with `MIXERLINE_COMPONENTTYPE_SRC_COMPACTDISC` (`0x1005`) / `mixerSetControlDetails` – the analogue CD-audio line of 1990s sound cards. Modern systems have no such line, so it failed silently and the music always played at full volume. The function body (249 bytes) is replaced in place by:

```
GetModuleHandleA("winmm.dll")            ; the loaded winmm.dll is ogg-winmm (game folder)
GetProcAddress(eax, "auxSetVolume")
auxSetVolume(0, vol | vol << 16)          ; ogg-winmm: CDDA volume, both channels
ret
```

## 5b. Intro video option (v1.5)

Single Player starts at `0x00408320`; for single player it checks disc 1 and plays `"%sData\data.v00"` with the DirectShow player at `0x0040B7A0` (FlipToGDISurface, normal cooperative level, RenderFile, wait for end or key). It always played. The Configuration dialog (resource 331) already had an **Intro Attract** checkbox (id 1067) stored in `[0x4F5258]` – the last dword of the `Config.dat` block (`0x4F50B8`, `0x1A4` bytes) – but it only enabled the attract video after 30 s idle in the menu (`0x0040BEBD`).

**Fix:** `0x00408367` (19 bytes) → `jmp` INTRO cave: set `[0x4F5374] = 1` (replaced instruction), skip to `0x004083BE` if multiplayer (`[0x4BCD90] != 0`, as before) or if `[0x4F5258] == 0`, else continue at `0x0040837A`. The checkbox text is changed to "Intro Videos " (same UTF-16 length, so the dialog template keeps its size).

## 5c. Uncensored speech and cheat keys (v2.0)

Both are applied by `apply_options` in the DLL, called from the `0x0043C7D1` hook, i.e. after the game's own registry read. Settings come from `creedfix.ini`.

**Speech.** `0x00431290` builds the file name `data\sfx\d%02d_%03d_%01d%01d.sfx`; the last digit is 1 for the uncensored recording (124 lines have one) and 0 otherwise. It tries the `1` file only while the *Parent Lock* is open: `[0x4F5384]` (`LockCode`) equals the sum of the first three characters of the password at `0x4F5388`. At start-up the game reads `Password`, but passes the *value* of `[0x4F5384]` (0) instead of its address as the buffer for `LockCode` (`0x0043C767`), so the saved code is never loaded. With a password in the registry the game therefore always starts censored; with no registry key the password is empty, 0 = 0, and it starts uncensored. The patch sets the code to the password sum, or to −1 for `UncensoredSpeech=0`.

**Cheat keys.** If the value `Insomnia Entertainment` exists under `HKEY_CLASSES_ROOT\The Creed`, `[0x4F536C]` is set to 1 (`0x0043C5EF`) and the main loop calls the key handler `0x004055F0` (`0x00408580`). The patch adds a *Cheat Keys* checkbox to the Configuration dialog (template 331): the `push 0x43CE90` at `0x0043CAFB` now passes `config_dlgproc`, which calls the original dialog procedure, adds a row on `WM_INITDIALOG` and on OK sets the flag and saves `CheatKeys` to `creedfix.ini`. Until that key exists the registry value decides; afterwards the ini does. A second value, `Insomnia Presents` (`[0x4F5370]`), only swaps the player model and textures (`data/special.*`) and is not used by the patch.

## 5d. Launcher logo and display scaling (v2.0)

The launcher (template 311) is laid out in dialog units, which grow with the DPI, but its logo is an `SS_BITMAP` static that always takes the bitmap's 378×113 pixels. When the process sees a DPI above 96 the logo is left small in the top-left corner. The `push 0x43CAB0` at `0x0043C840` now passes `launcher_dlgproc`, which stretches the bitmap to the template's 256×73 dialog units after `WM_INITDIALOG`. At 100% the size already matches and nothing is changed.

## 5e. Black margins around the videos (v2.0)

**Symptom:** the desktop and the taskbar are visible at both sides of every video.

**Cause:** the startup video (`0x004083A0`), the attract video (`0x0040BF0F`) and the three endings (`0x0040EA64`, `Data.v01`-`.v03`) share the player at `0x0040B7A0`. It drops DirectDraw to `DDSCL_NORMAL` and calls `IVideoWindow::put_FullScreenMode(OATRUE)`; on Windows 11 the resulting window covers the monitor (1920x1080 in the log), but the margins beside the 4:3 picture are not painted and show what is behind the window.

**Fix:** a black, topmost, non-activating window over the whole monitor, directly behind the video window. It runs in its own thread, because the game processes no window messages in the player or in the menu. The player itself is unchanged.

- `0x0040B7C6` (right after `SetCooperativeLevel`): `backdrop_show`.
- `0x0040B920` (wait loop, at least every 300 ms): `backdrop_tick` finds the video window (the largest visible top-level window of the process other than the game's), keeps the backdrop just below it, and hides the backdrop while another program is in front (Alt+Tab).
- `0x0040BA2C` (end of the player, after exclusive mode is set again and the textures are reloaded): `backdrop_end` moves the backdrop behind the game window and destroys it 2 seconds later. Destroying it before the mode change let the desktop flash before the menu.

The video window and backdrop sizes are written to `creedfix.log`.

## 6. Graphics wrapper settings (dgVoodoo2 2.87.6)

Findings from testing on Windows 11 (Intel iGPU):

| Setting | Value | Why |
|---|---|---|
| `AppControlledScreenMode` | `true` | `false` (forced windowed) → game minimises after the intro and never recovers |
| `FullScreenMode` | `true` | |
| `ScalingMode` | `stretched_ar` | `centered` shows a 640×480 box |
| `FastVideoMemoryAccess` | `false` | `true` → image freezes on the last menu frame (game draws via Lock) |
| `PrimarySurfaceBatchedUpdate` | `false` | `true` → menu selector never shown (menus draw straight to the primary surface) |
| `PresentationModel` | `discard` | with batching off, keeps the menu fast |
| `CaptureMouse` | `false` | `true` keeps the cursor locked to the game after Alt+Tab |

DxWnd + Ramp (Non-Accelerated build): the Ramp device lights by writing colour ramps into the 8-bit palette; under emulation characters and the cursor come out black and scenes very dark – not fixed.

## 7. Alt+Tab / Ctrl+Alt+Del (v1.3)

**Symptom:** after leaving the game it could not be brought back (sound kept playing), and the mouse stayed locked to the game.

**Evidence (Task Manager dump):** main thread inside `0x0042A180`, the per-frame message pump. When `IDirectDraw4::TestCooperativeLevel` ([`0x4F6A08`] vtable `+0x68`) fails, the game loops on `WaitMessage` until it succeeds again, then calls `RestoreAllSurfaces` (`+0x64`) and reloads its textures (`0x0040A7B0` accelerated / `0x0040A4D0` software). Under dgVoodoo2 exclusive mode is never reported back, so the loop never ends; the audio runs on its own thread.

Also: the window procedure (`0x0043C3F0`) only handles `WM_DESTROY`, `WM_CLOSE`, `SC_KEYMENU` and `0x3B9`; the DirectInput keyboard is set to `DISCL_EXCLUSIVE | DISCL_BACKGROUND` (9) at `0x00405FC1` and is never re-acquired; the mouse has no cooperative level set.

**Fix:**
- WndProc `0x0043C3FA` → `jmp 0x004883A4` (v1.4 address): on `WM_ACTIVATEAPP` store `[0x4F8F00] = !wParam`, then continue the original code. `0x4F8F00` lies in the zero-filled tail of the `.data` page (`VirtualSize` ends at `0x4F86D0`), which nothing else references.
- Pause loop: `0x0042A205` and `0x0042A254` test `[0x4F8F00]` instead of calling `TestCooperativeLevel`. On return the original restore/reload path runs unchanged.
- Keyboard cooperative level `9` → `0xA` (`NONEXCLUSIVE | BACKGROUND`; background is kept because the game never re-acquires the device).
- dgVoodoo2 `CaptureMouse = false`.

**Cursor gone after returning (v1.4):** the mouse is read with `GetDeviceState` in immediate mode (`0x0040884D`, deltas in `0x004E7BF0`, added to the cursor at `0x004F6FF0/F4`). For relative axes that returns the movement since the previous read, so everything done on the desktop while the game was paused arrived in one frame and threw the cursor far off screen. Fix: on leaving the pause loop (`0x0042A25D`) a `call` to the MOUSE cave does one throw-away `GetDeviceState` before the original restore path.

Layout in v1.5 (built directly from the original exe by `tools/dev/build_v1.5.py`): `.text` caves CLIP `0x004882D0`, CD `0x00488328`, REG `0x00488384`, WND `0x004883A4`, INTRO `0x004883C4`, MOUSE `0x004883EC` (the zero padding is now used up to `0x00488400`); strings in the zero slack after `.rdata` (`0x0048AA30`, `.rdata` `VirtualSize` `0x1A23` → `0x1C00`). The PE `TimeDateStamp` is changed only to give the release build a hash that Windows Smart App Control accepted in testing.

## 8. Known remaining issues

- **Smart App Control** (Windows 11) blocks unsigned executables without reputation, so the patched `Creed.exe` may be blocked until it is code-signed.

- **Videos** are not scaled by dgVoodoo2: they play in a full-screen DirectShow window, with black margins (section 5e).
