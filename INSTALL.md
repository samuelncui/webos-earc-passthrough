# Install, build, update, uninstall

A runbook for putting webos-earc-passthrough on a rooted LG webOS TV and keeping it there, written
so that you or a coding agent you point at this file can follow it: check the TV, choose between
the prebuilt release and a build for your TV, install, check that it works, update, uninstall.

**For an agent**: work through the steps in order from a checkout of this repository on a Linux
machine that reaches the TV over SSH, and keep to [AGENTS.md](AGENTS.md#rules-for-any-lg-tv). Ask
the TV's owner before you install, uninstall, change the TV's settings or restart it. When a check
does not give what this file says, stop and report what it gave.

In the commands, `TV` is `root@` and the TV's address, for example `TV=root@192.0.2.10`.

## 1. Check the TV

The TV needs:

- **root with the Homebrew Channel**: root SSH with a key, and its boot hooks
  (`/var/lib/webosbrew/init.d`). Rooting is not covered here (see webosbrew.org);
- **webOS 26** with GStreamer 1.24.10: the copies of LG's components are built from LG's webOS 26
  source, and the plugin uses this firmware's decoder interface (KNOWN_ISSUES.md, "Compatibility");
- **automatic software updates turned off** (General → System → Software Update): an update is not
  detected (step 6);
- **neither dts_restore_plus nor webos-lghd**: they replace or add the same components;
- for passthrough, **a soundbar or receiver on eARC** that supports TrueHD and DTS (ARC cannot
  carry them). Without one the TV decodes (README.md, "How it plays").

```sh
ssh $TV 'f=/tmp/sysinfo.$$
luna-send -i luna://com.webos.service.tv.systemproperty/getSystemInfo \
  "{\"keys\":[\"modelName\",\"firmwareVersion\",\"sdkVersion\"]}" >$f 2>&1 & p=$!
sleep 2; kill $p; cat $f; rm -f $f; echo
gst-inspect-1.0 --version | sed -n 2p
ls /var/lib/webosbrew/init.d /media/developer
grep -c " /usr/lib/gstreamer-1.0/" /proc/mounts'
```

Expect the model, firmware and SDK version (`"firmwareVersion":"43.21.98"`, `"sdkVersion":"11.2.0"`
on the tested TV), `GStreamer 1.24.10`, the boot hook directory, no directory or boot hook of
dts_restore_plus or webos-lghd (`lghd`), and `0` mounts over LG's plugins (more mean another tool
replaces them, or this one is installed already).

## 2. Choose: prebuilt release or your own build

Tested on an LG OLED65G6PSA (webOS 26, SDK 11.2.0, firmware 43.21.98) with an LG S80TR soundbar on
eARC. The release on GitHub is built for that TV's firmware. Its
installer installs nothing on a TV whose LG files differ from that firmware's; other models
with the same firmware may have the same files, but none has been tried. On a TV that reports
another firmware or SDK version, build for it (step 4). Why it matters: KNOWN_ISSUES.md,
"Compatibility".

## 3. Install the prebuilt release

```sh
V=0.1.0; N=webos-earc-passthrough-$V-armv7
curl -fLO https://github.com/samuelncui/webos-earc-passthrough/releases/download/v$V/$N.tar.gz
curl -fLO https://github.com/samuelncui/webos-earc-passthrough/releases/download/v$V/$N.tar.gz.sha256
sha256sum -c $N.tar.gz.sha256
tar xzf $N.tar.gz
scp -r $N $TV:/tmp/
ssh $TV sh /tmp/$N/install.sh
```

It copies everything to `/media/developer/earcpass` and installs two boot hooks that apply it now
and at every boot: the bind mounts of the copies over LG's files, and a GStreamer registry overlay
(shared with other plugins) that loads the plugin `earcpass`. Nothing on the system partitions is
written. Its last line is `done: start a new playback (log: /tmp/earcpass.log, settings:
/media/developer/earcpass/earcpass.conf)`. If it says `this release is for another firmware or TV`
or `... does not load on this TV; nothing installed`, nothing was changed: build for your TV.

## 4. Build for your TV

Needs a Linux x86-64 machine with git and podman, about 3 GB of disk and access to LG's open source
site; the first build streams 3.9 GB from it. With docker, build the image with `docker build -f
Containerfile -t webos-earc-passthrough-build .` and run the steps with `docker run` instead of
`podman run`.

```sh
git clone https://github.com/samuelncui/webos-earc-passthrough && cd webos-earc-passthrough
podman build -t webos-earc-passthrough-build .
scripts/fetch-sysroot.sh $TV
for s in ffmpeg cross-build build-lg-plugins; do
  podman run --rm --network host -v "$PWD":/src:Z -w /src webos-earc-passthrough-build scripts/$s.sh || break
done
scripts/fetch-stock.sh $TV
podman run --rm --network host -v "$PWD":/src:Z -w /src webos-earc-passthrough-build scripts/package.sh
```

- `fetch-sysroot.sh` copies the TV's libraries into `build/sysroot`, only for linking.
- `ffmpeg.sh` builds a minimal static FFmpeg (LGPL configuration); `cross-build.sh` builds
  `build/armv7/libgstearcpass.so` against the TV's libraries with `--no-undefined`, so a symbol
  the TV lacks fails here, and prints the newest glibc symbol it uses.
- `build-lg-plugins.sh` builds the copies of LG's components into `build/armv7/lg/` from LG's
  source of the tested TV: model OLED65G6PSA, release "webOS26 WO 2.0", GStreamer 1.24.10, set at
  the top of the script (`OSS_FORM`, `PKG`, `PKG_SHA256`, `GST_VER`). For a TV with other firmware,
  find the source release of its model and firmware on opensource.lge.com, set those values to it
  (the release id and file index the site's download form posts, the GStreamer package in it and
  that file's SHA-256) and run it again. Each patch must find its anchor in the source exactly as
  often as expected and the result must have LG's exports and features, or the build stops: a stop
  there means LG's source differs and the patches need adapting (DEVELOPMENT.md, "LG's GStreamer
  components").
- `fetch-stock.sh` records the SHA-256 of each of LG's files the copies replace, as your TV has
  them, in `build/armv7/lg/stock.sha256`; the package installs only on a TV whose files match.
- `package.sh` writes `build/dist/webos-earc-passthrough-VERSION-armv7.tar.gz` and its `.sha256`.

Install it as in step 3, from `build/dist` instead of the download.

## 5. Check that it works

```sh
ssh $TV 'sh /var/lib/webosbrew/gst-overlay.sh status; sh /media/developer/earcpass/lg-plugins.sh status'
```

Expect `INSTALLED (bind-mounted)` with `/media/developer/earcpass/plugins` among the plugin
directories, and `bound` for each of the nine copies. `LG's` instead means the copies are not in
place; `ssh $TV sh /media/developer/earcpass/lg-plugins.sh verify` names LG's files that
differ from the firmware they were built for.

Set the TV up (README.md, "Set up"). An agent can set the sound output and the digital output over
SSH; eARC Support is set in the TV's menu:

```sh
ssh $TV 'for c in "luna://com.webos.service.apiadapter/audio/changeSoundOutput {\"output\":\"external_arc\"}" \
  "luna://com.webos.settingsservice/setSystemSettings {\"category\":\"sound\",\"dimension\":{\"audioInput\":\"media\"},\"settings\":{\"soundOutputDigital\":\"passThrough\"}}"; do
  luna-send -i ${c% *} "${c#* }" & p=$!; sleep 2; kill $p; echo; done'
```

The digital output call must answer `"returnValue":true`; its reading is no check, because it does not
tell the mode in effect (FINDINGS.md, "Other"). The sound output call may print nothing; read it back:

```sh
ssh $TV 'f=/tmp/sound.$$; luna-send -i luna://com.webos.settingsservice/getSystemSettings \
  "{\"category\":\"sound\",\"keys\":[\"soundOutput\"]}" >$f 2>&1 & p=$!
sleep 2; kill $p; cat $f; rm -f $f'
```

Expect `"soundOutput":"external_arc"`.

Then play a file with a TrueHD or DTS track in the app and read the plugin's log:

```sh
ssh $TV cat /tmp/earcpass.log
```

Each playback logs the sound settings, what the receiver takes and the mode: `bitstream mode
(start)` when the settings and the receiver allow passthrough, `decoding mode (start)` otherwise,
and `TV decoder: slot N` when it goes through the TV's decoder. With passthrough the receiver shows
Dolby Atmos (or TrueHD) or DTS. From a checkout, `TV_HOST=... tests/tv-play.sh FILE 15` plays a
file in a test app and prints what reached the receiver (TESTING.md).

## 6. Update

- **A new release**: install it as in step 3. The installer replaces the plugin and the copies and
  keeps `earcpass.conf`.
- **LG firmware**: uninstall first (step 7), update, then build for the new firmware (step 4) and
  install that. Updated with the plugin installed, the TV keeps LG's new files, but the plugin
  still loads (KNOWN_ISSUES.md, "Compatibility").

## 7. Uninstall

```sh
ssh $TV sh /tmp/$N/uninstall.sh
```

`$N` is the release directory's name (step 3); copy it to the TV again first if a restart has
cleared `/tmp`. LG's components
come back, `/media/developer/earcpass` (with `earcpass.conf`) is removed, and other plugins in the
shared registry overlay keep working; the overlay and its boot hook go only when no plugin is left
in it.

## 8. When something is wrong

See README.md, "Troubleshooting", and [KNOWN_ISSUES.md](KNOWN_ISSUES.md). To report a problem,
include the TV's model, firmware and SDK version (step 1), the output of step 5's status command,
and `/tmp/earcpass.log`, `/tmp/earcpass-boot.log` and `/tmp/gst-overlay-boot.log` from the TV.
