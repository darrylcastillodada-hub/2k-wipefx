# 2K WipeFX (v0.1.1, discovery build)

Separate project from DisplayFX. It hooks the game's broadcast wipe / replay / highlight functions, writes a log of when each one runs
and for how long, and has two **experimental** switches to skip or swap the team-shield wipe. By default it only logs.

## Install (no classes.dex edit)
1. Build: push to GitHub, open Actions, download the artifact `libwipefx-arm64-v8a` (`libwipefx.so`).
2. Put `libwipefx.so` in the APK at `lib/arm64-v8a/`, next to the game lib.
3. Make the game lib depend on it:
   `patchelf --add-needed libwipefx.so libnba2k20_clean_opt.so` (Termux: `pkg install patchelf`), or `sh tools/inject-needed.sh libnba2k20_clean_opt.so`.
4. Re-sign and install. It can sit next to DisplayFX; they hook different functions.

## Step 1: find the shield wipe (log only)
Play until the shield wipe shows after a made basket, then read `wipefx.log`. v0.1.1 tries, in this order: `Android/data/<package>/files/`, `/data/data/<package>/files/`, `/storage/emulated/0/AngkolFX/` (creating the folder if needed). Lines that cannot be written early at start-up are kept and written later.
Each hooked function logs `begin` when it starts being called and `ended (N calls, X s)` when it stops. Example of what to look for:

    [ 812.340] FlowState_TeamWipe: begin
    [ 813.910] FlowState_TeamWipe: ended (94 calls, 1.57 s)

That tells which function is the shield scene and how long it lasts. Send me the log (the part around one wipe).
Lines `missing: ...` mean the game build does not export that function. `hooks installed: N / 20` is the summary.

## Step 2: experimental switches
Create `wipefx.cfg` in the same folder as the log (any of the three above) (re-read about once per second, no restart needed):

    mode=log          # default: only log
    mode=skip         # Wipe_Update gets a huge time step so wipes finish at once (all wipes, not only the team shield)
    skipdt=100        # time step used by mode=skip, seconds
    mode=redirect     # FlowState_TeamWipe runs another wipe instead
    redirect=whiteflash   # or: warp, player

Both are untested guesses from function names. If a wipe hangs or the game freezes, set `mode=log` (or delete the file).

## Hooked functions
`FlowState_TeamWipe / PlayerWipe / WarpWipe / WhiteflashWipe / HalfTimeWipe / HalfTimeOutroWipe / HalfTimeSegmentWipe / AroundTheLeagueWipe`,
`Wipe_Update / InitModule / DeinitModule`, `InstantReplay_StartPlayback / StopPlayback / IsPlayingBack`,
`HighlightPackage_PlayPackage`, `HighlightReel_SkipToHighlight / IsPlaying`, `PresentationFlow_SkipPregame`, `Presentation_AllowPregame`, `PregameHype_Start`.

## Notes
- Only runs in the main game process (the process name must equal the package name).
- The package name and game lib are detected at start-up, so it works in repackaged APKs. The game lib is found by name first, then by looking for the `Wipe_InitModule` export.
- Debug: the environment variable `WIPEFX_DIR` moves the log / cfg folder (used for PC tests).
- Not verified on a device. The hook logic was tested on a PC with a fake game lib and a stub hook library.
