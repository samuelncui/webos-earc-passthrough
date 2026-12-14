#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Run one shell command on the TV through Homebrew Channel's failsafe telnet and print its output.

In its failsafe mode Homebrew Channel starts telnetd with a root /bin/sh and no login on port 23,
and neither SSH nor the boot hooks; tests/tv-power.sh uses this to turn the screen off and reboot.

  tests/tv-telnet.py HOST COMMAND [PORT]        exit status: the command's (255 if none came)

Telnet options the server offers are refused, so the session stays plain text; the output is cut
out between two marker lines, which leaves the echoed command and the prompts out.
"""
import re
import socket
import sys
import time

IAC, DONT, DO, WONT, WILL, SB, SE = 255, 254, 253, 252, 251, 250, 240


def main():
    host, command = sys.argv[1], sys.argv[2]
    port = int(sys.argv[3]) if len(sys.argv) > 3 else 23
    tag = "tvtelnet%d" % time.time_ns()
    sock = socket.create_connection((host, port), timeout=10)
    sock.sendall(("echo %s-start; %s; echo %s-end$?\n" % (tag, command, tag)).encode())
    text, data, deadline = "", b"", time.time() + 120
    end = re.compile(r"^%s-end(\d+)$" % tag, re.M)
    while time.time() < deadline:
        try:
            chunk = sock.recv(4096)
        except socket.timeout:  # a command that prints nothing for a while (a wait loop)
            continue
        if not chunk:
            break
        data += chunk
        out = bytearray()
        i = 0
        while i < len(data):
            b = data[i]
            if b != IAC:
                out.append(b)
                i += 1
            elif i + 1 >= len(data):
                break
            elif data[i + 1] in (DO, DONT, WILL, WONT):
                if i + 2 >= len(data):
                    break
                if data[i + 1] in (DO, WILL):  # refuse every option
                    sock.sendall(bytes([IAC, WONT if data[i + 1] == DO else DONT, data[i + 2]]))
                i += 3
            elif data[i + 1] == SB:
                j = data.find(bytes([IAC, SE]), i)
                if j < 0:
                    break
                i = j + 2
            else:
                i += 2
        data = data[i:]
        text += out.decode(errors="replace").replace("\r", "")
        m = end.search(text)
        if m:
            lines = text[:m.start()].split("\n")
            start = max((k for k, l in enumerate(lines) if l == tag + "-start"), default=-1)
            sys.stdout.write("\n".join(lines[start + 1:]))
            sock.close()
            return int(m.group(1))
    sock.close()
    sys.stderr.write("no answer from the shell on %s:%d\n" % (host, port))
    return 255


if __name__ == "__main__":
    sys.exit(main())
