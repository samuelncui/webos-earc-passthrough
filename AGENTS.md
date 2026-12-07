# Rules for agents working on this repository

- Run TV tests in the background, one at a time per TV (`tests/tv-play.sh` takes a lock).
- Never write ALSA controls on the TV, and read them one at a time, never all at once (a write was
  followed by a DSP crash and a watchdog reset; see FINDINGS.md).
- Do not update the TV's firmware and do not install dts_restore_plus: the copies of LG's demuxer
  plugins are built for firmware 43.21.98 and are bound over LG's files without a firmware check
  (DEVELOPMENT.md, "LG's demuxers").
