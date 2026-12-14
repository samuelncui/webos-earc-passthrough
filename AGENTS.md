# Rules for agents

For coding agents working with this repository, on its code or on a TV. `CLAUDE.md` is a link to
this file.

## Where things are, and where new content goes

Each fact lives in one file; the others link to it. Put new content where this table says.

| File | Holds | Add here |
|---|---|---|
| `README.md` | what the plugin does, setting the TV up, the settings, troubleshooting | user-visible behaviour and settings |
| `INSTALL.md` | a runbook: checking the TV, installing, building for a TV, updating, uninstalling | install, build and update steps and their checks |
| `KNOWN_ISSUES.md` | every open problem: compatibility, limits of the TV, defects, unverified cases, testing gaps | any problem not fixed yet, also pending work; remove it when fixed |
| `DEVELOPMENT.md` | how the plugin works and why, the code layout, the development loop, making a release | design decisions with their reason |
| `TESTING.md` | the test tools, the suite, samples, diagnostics on the TV | how to test or look into a TV |
| `FINDINGS.md` | what LG's platform does, measured and dated; the earlier route; dead ends | anything learned about the TV, the soundbar or GStreamer |
| `CLAUDE.local.md`, `.local/` | a checkout's own test TV and its rules (not in Git) | addresses, hardware ids, the microphone set-up, local scripts, rules for that TV |

Write in English. Describe the current state: when a change makes a statement untrue, fix it in the
same change, and move findings that no longer describe the plugin to "The earlier route" or "Dead
ends" in FINDINGS.md. Date findings (YYYY-MM-DD) and say what was measured.

## How to fix things

Fix a problem where it is owned, from first principles, and remove the mechanism it replaces: a
process that has to keep running is a service of the init system (systemd), not something a loop
restarts; a state change is subscribed to, not polled; a precondition is checked where it can be
observed, not waited out with a guessed delay. Do not add a workaround on top of a workaround.

## Setting the plugin up on a user's TV

Follow [INSTALL.md](INSTALL.md) and the rules for any LG TV below.

## Rules for any LG TV

- Write no ALSA controls on the TV, and read them one at a time (`amixer -c 0 cget name=...`), never
  all at once: a write was followed by a DSP crash and a watchdog reset, and reading all returns
  garbage (FINDINGS.md, "Crashes and hangs").
- Do not read the DSP module graph (`/proc/aaudio/dot_module_connection`) while a playback starts
  or the sound settings or audio track change: it can deadlock the audio driver until a reboot.
- Keep the plugin away from a TV with dts_restore_plus or webos-lghd, and away from firmware
  updates: uninstall before LG's firmware is updated (INSTALL.md, step 6).
- Start `luna-send` with `-i`, read its first reply and kill it (`-n 1` printed nothing on the
  tested TV).
- Do not switch the TV off or restart it while Homebrew Channel's startup runs (its flag
  `/var/luna/preferences/webosbrew_failsafe` exists, until about 10 s after the boot hooks): the next
  boot is then its failsafe mode, without SSH or boot hooks (FINDINGS.md, "Other").
- If the TV plays nothing at all after a crash, it needs a restart (README.md, "Troubleshooting");
  on someone else's TV, ask first.

## Testing on a TV

- Before TV work in a checkout that has them, read its untracked `CLAUDE.local.md` and
  `.local/README.md`: they hold that test TV's addresses and the rules its owner set for it. Put
  such details there, never in tracked files.
- Run TV tests in the background, one at a time per TV (`tests/tv-play.sh` takes a lock).
- Judge a playback by the microphone check (`MIC_REC`, `tests/mic.py`: the expected track heard,
  no raised noise floor), not by the format the soundbar shows, which can be right while the sound
  is noise. Without the microphone, report that the sound was not checked.
