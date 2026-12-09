# qi checklist

The ranked follow-up list for qi. Each item gets one turn: implement it, verify
it in a real terminal, add a regression check, keep `make check` green, then
review the change with fresh eyes and commit it with the tarball regenerated.

- [x] 1. Trailing whitespace is stripped on every save — 1.1.95 (`f035cb1`)
- [x] 2. Tab width is measured in two places that disagree — 1.1.96 (`1eff1d6`)
- [x] 3. `Col:` reports a byte count, not the column drawn — 1.1.97 (`e13e10b`)
- [x] 4. A line past `MAX_LINE_LEN` stops taking edits — 1.1.98 (`34f1a27`)
- [x] 5. SIGTERM/SIGHUP does not reach an editor waiting for a key — 1.1.99 (`153e079`)
- [x] 6. No keyboard selection for copy and cut — 1.1.100 (`60bad37`)
- [x] 7. The keyboard selection never arrives inside tmux — 1.1.101 (`c1a26be`)
- [x] 8. Search is forward-only, case-blind, not whole-word, and cannot repeat — 1.1.102 (`662ae01`)
- [x] 9. Paths are silently truncated at 256 bytes — current_filename, prompts and .swp names — 1.1.103
- [x] 10. No horizontal no-wrap mode — qi always hard-wraps long lines — 1.1.104
- [x] 11. Save truncated the file before writing it, and checked nothing — 1.1.106 (`81f554e`)
- [x] 12. The recovery file was never written for a file in a subdirectory — 1.1.106 (`81f554e`)
- [x] 13. Saving a Windows file rewrote every line ending — 1.1.106 (`81f554e`)
- [x] 14. A prompt or the help window ignored SIGTERM, so a killed session left an editor behind — 1.1.107 (`33ba112`)
- [x] 15. Syntax highlighting had no JSON, YAML, HTML/XML, Go or SQL — 1.1.109 (`c06ddb8`)
- [x] 16. A resized window kept the old view, so the cursor sat off-screen until the next key — 1.1.111 (`345b4bc`)
- [x] 17. A resize left the help, about and command boxes at the size they were built with — 1.1.112 (`b5132d7`)
- [x] 18. The popup resize code repeated itself, and section 32 repeated its own checks — 1.1.113 (`543784e`)
- [x] 19. A recovery file older than its file was offered, and a failed Save As removed the old recovery file and the old name — 1.1.114 (`0da1238`)
- [x] 20. The 1.1.114 fix repeated its swap-name step twice and opened the recovery file twice — 1.1.115 (`4882475`)
- [x] 21. The recovery file was cut short before it was written, so a failed write left a piece of the work — 1.1.116 (`6bdb821`)
- [x] 22. The atomic write carried a one-caller wrapper and a comment that told its story twice — 1.1.117 (`4f5f6e2`)
- [x] 23. Two sessions on one file shared a recovery file, so the second wrote its text over the first's — 1.1.118, shipped in 1.1.119 (`781580c`)
- [x] 24. A session opened with `-r` took no lock, so after F3 it wrote a recovery file that nobody owned — 1.1.119 (`781580c`)
