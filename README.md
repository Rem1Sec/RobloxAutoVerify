# Security AutoHold

A small native Windows (x64) GUI app that watches for the Roblox Security hold prompt
("Hold the button to confirm you're human."), presses and holds its navy button, tracks the
blue fill of the button from 0% to 100%, waits 1 second after it is completely filled, then
releases the mouse button.

## Build (MSVC, C++20, x64)

Requires Visual Studio 2022/2026 with the **Desktop development with C++** workload and
CMake 3.20+.

```powershell
git clone https://github.com/Rem1Sec/RobloxAutoVerify.git
cd RobloxAutoVerify
cmake -S . -B build -A x64
cmake --build build --config Release
.\build\Release\RobloxAutoVerify.exe
```

The target is a GUI-subsystem executable (`WIN32`), so there is no console window.

## UI

A compact dark window (400x236 logical px) opens in the bottom-right corner. All UI text is
in English:

- dark gradient backdrop with a rounded card (rounded window corners on Windows 11, dark
  title bar tinted to match the backdrop);
- header: pulsing status dot (grey idle, blue holding, green done) + `SECURITY AUTOHOLD`
  on the left, `Exit` + `F8` keycap on the right;
- big headline (`Waiting for verification`, `Verification found`, `Holding the button`,
  `Filled to 100%`, `All done`) and a two-line explanation under it;
- `BUTTON FILL` caption with the live percentage (`—`, `0%`, `NN%`, `100%`, `DONE`) on the
  right, and a rounded progress bar below it. The bar eases toward the measured fill at
  25 fps instead of jumping between probe samples.

`F8`, `Alt+F4`, or the window close button exit the app. The worker thread is joined and the
injected mouse button is always released on shutdown.

## Behaviour

Every ~220 ms the worker lists visible top-level windows in z-order whose owning process exe
name contains `roblox` (from 120x120, title not required, so an owned prompt popup is not
missed; windows whose process cannot be queried are kept only with the stricter 400x300 +
title shape and a `process?` label). It captures each window's client area with `BitBlt`
(Per-Monitor-V2 DPI aware) and looks for the wide navy button on a white panel:

1. `button_finder.cpp` scans rows for blue pixels, groups them into a wide bar band, locates
   the button rect and validates the white panel around it (at least 4 of 6 margin samples).
2. The window is brought to the foreground **only when no Roblox window is foreground**; if
   any window of Roblox (or the popup at the click point) already owns the foreground, focus
   is left alone. The cursor moves onto the button and hovers 180 ms so hover styling settles,
   then the screen is captured as the **unfilled baseline**.
3. The click point is recomputed with a fresh `ClientToScreen(hwnd, (0,0))` (the input point
   must be zeroed on every call) and validated: the client size must still match the captured
   frame, and the point must lie inside both the client rect and the virtual screen. It is
   then hit-tested with `WindowFromPoint`, with a z-order walk over visible top-level windows
   as fallback when `WindowFromPoint` returns nothing (e.g. a protected, elevated target). The
   attempt is skipped when the point belongs to this app's own window or to a different
   process than the tracked Roblox window. The top-level window at the point becomes the focus
   anchor for the hold, so an owned popup of the same process keeps the hold alive when the
   click activates it; if no window resolves at the point, the captured window is the anchor.
4. Left mouse down via `SendInput`. The cursor is pinned to the button centre every 25 ms.
5. Every 80 ms the client area is recaptured and `MeasureButtonChange` compares 8 rows of
   button pixels against a reference frame. Only pixels that match the median button
   background in the reference frame are sampled (label glyphs and their anti-aliased fringe
   are excluded), and any pixel whose RGB distance from the reference is >= 30 counts as
   changed. Fill = changed samples / total samples. Because any colour shift counts, the fill
   colour does not have to be known in advance.
6. Zero point: normally the unfilled baseline. If the first probe after pressing already
   changed >= 55% of the button, the press itself repainted the button, so that frame becomes
   the pressed reference (fill 0). A jump from mostly unfilled to full within the first second
   after pressing is treated the same way (delayed press styling) instead of releasing.
7. When fill >= 0.97 the UI switches to `Filled to 100%` and starts the 1 s timer. If fill
   stays >= 0.97 for 1000 ms, the button is released, the cursor and `All done` are shown for
   1.1 s. Any drop below 0.97 restarts the timer.
8. The button is also released if the prompt window closes, the button disappears or the white
   panel disappears for two probes, the foreground leaves every Roblox window and the focus
   anchor, or 90 s pass (`Timed out`, then retry). A failed `SendInput` shows the Win32 error in
   the UI.

### One fill per prompt

After a completed hold the prompt usually stays on screen for a few seconds while Roblox
finishes verification, with its button still bright blue and full. The app does not press that
button again:

- `ClassifyButtonState` looks at the button interior's dominant colour. The captured unfilled
  background is `(35,54,121)` navy; the captured full fill is `(51,95,255)` bright blue
  (threshold `kFilledMinBlue = 200`). Anything that is not a hold-button blue is `Absent`.
- A prompt is pressed only while its button state is `Unfilled`. A prompt found already
  filled or partially filled is ignored, and the app waits.
- After `Filled`, `PromptGone` or `WindowClosed` the app stays disarmed until the prompt
  disappears or its button stays `Unfilled` for 3 consecutive polls (~0.5–0.7 s). The prompt
  disappearing means success; a sustained unfilled button means verification failed and the
  app presses again in place.
- During a hold, a probe whose button state is `Absent` (for example the prompt closed and the
  area went white) counts as the prompt being gone, not as a 100% colour change.

## Log file

The worker appends a plain-text log next to the exe: `RobloxAutoVerify.log` (starts over once
it exceeds 4 MiB). It records each detected prompt (hwnd, pid, exe, button rect), foreground
changes and raise attempts, the press (target point, hit-tested windows, pids, class names),
the hold end reason with duration, and throttled probe lines:

```
probe t=1234ms fill=0.420 panel=1 ref=unfilled bg=(38,46,92) left=(32,92,190) mid=(38,46,92) right=(38,46,92)
```

`bg` is the dominant button colour of the current frame; `left`/`mid`/`right` are the medians
of the three thirds. If the normal flow is ever off, these colours and fill numbers show
exactly what the detector saw. Arming decisions are logged as `prompt closed after completed
hold`, `prompt button reset to unfilled ... retrying`, or `prompt button is not unfilled ...
waiting for it to close or reset`.

## Tuning / limits

- Button colour (`IsHoldButtonBlue`), the unfilled/filled background samples
  `(35,54,121)` / `(51,95,255)`, and panel whiteness (`IsPanelWhite`) came from Roblox
  captures and the log; `kChangeMinDistanceSquared`, `kBackgroundMatchTolerance`,
  `kFullFillThreshold`, `kPressRebaseFraction`, `kResetConfirmPolls` are estimates and can be
  tuned from the log.
- The unfilled/filled split assumes the successful full bar stays bright blue until the
  prompt closes, which is what the current log shows. A prompt that resets to navy in place
  is treated as a failed attempt and retried after 3 confirming polls.
- The fill baseline is captured after a 180 ms hover settle, so a hover-only highlight is
  ignored; a press state that repaints the button is handled by the pressed reference.
- `FindHoldButton` scans the top 60% of the captured client area; a prompt popup whose button
  sits lower is still found through the Roblox window underneath it (the screen capture
  includes the popup overlay).
- Run at the same integrity level as Roblox; medium integrity cannot inject input into an
  elevated window (the UI will report the Win32 error).
- `F8` is a global poll.

## License

[MIT](LICENSE). This project is not affiliated with or endorsed by Roblox Corporation.
