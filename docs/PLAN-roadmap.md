# Roadmap: darling-freebsd

Updated 2026-12-27. This file replaces two older plans that were written before
processes, windows and Chrome worked. What each step looked like while it was
being solved is in the git history and in the dated notes (see the end).

## Goal

Unmodified macOS x86-64 programs run on FreeBSD well enough to be used. Chrome
is the measure: it needs processes, Mach IPC, windows, fonts, input, media and
the network at once, so nothing it touches can stay a stub.

## Where it stands

A run of Chrome for Testing 154 is judged by ten steps, read from its log and
from a screenshot. Of the last seven runs of one build six took all ten:

1. the installed images are the ones built from this tree
2. the guest starts
3. the Chromium framework is loaded
4. the compositor offers `xdg_wm_base`
5. the helper processes start
6. a window is created
7. the window becomes visible
8. its content is attached
9. the run lives to its end without a fatal signal
10. the page is seen in the frame

The seventh run ended after step 8: `pthread_cond_wait` returned an error to a
thread of the GPU process, and the process aborted. See "Steady runs" below.

Beyond the ladder, the same run opens ten network addresses, YouTube among them,
resizes the window, goes fullscreen, copies and pastes text and images and plays
video, with the colour fault listed below. `README.md` keeps the full list of
what works.

## Next

The order is the order of work. A line is done when its check passes on the
trunk, not when its code is written.

### 1. Everyday use of Chrome

| What | Done when |
|---|---|
| Steady runs | the probe of `pthread_cond_wait` is green, and three runs in a row take all ten steps |
| `<select>` menus | a menu opens in a page, a choice reaches the page, Escape closes it |
| Open and save panels | a file is picked and saved from a page; no view covers the buttons |
| Printing and "Save as PDF" | a page becomes a PDF with the chosen paper and margins |
| Keychain | an item is stored and read back after a restart; a foreign item is refused |
| Notifications and location | a page gets an answer, allowed or refused, and never waits for ever |
| Sound | a tone played in the guest is heard on the host |
| Video colours | no frame of the test clips shows another frame's colour, seeking included |
| Sharp text at scale 2 | the window buffer is in pixels of the output, not in points |
| The screen stays on during video | the compositor holds the idle inhibitor only while it plays |

### 2. Hardware graphics

Chrome draws in software today: its GPU process works on SwiftShader, the
software Vulkan driver that Chrome brings along. The bridge from the guest to
the host's Vulkan driver is in the tree, and Chrome has taken all ten steps over
it: `GL_RENDERER` then names llvmpipe, the host's software driver. Next is a
real card behind the same bridge.

Done when `GL_RENDERER` in `chrome://gpu` names the card and a WebGL page draws.
The "Hardware accelerated" lines of that page are no proof: they are there with
SwiftShader too.

### 3. Desktop programs

Finder from upstream Darling, and installing a program from a `.dmg`: open the
image, drag the program to Applications, start it. Only Finder and
DiskImageMounter are taken, not the whole of upstream: its AppKit and Foundation
are thousands of commits ahead, and one merge of that size could not be reviewed.
What the two need is added to our AppKit and CoreServices piece by piece, each
with its own probe. Chrome draws through the same AppKit, so every piece also
passes the ladder.

| Step | Done when |
|---|---|
| Icon grid | a Finder window shows a folder as icons, and one can be selected |
| Lists made of views | the sidebar and the list view are filled, cell-based tables still work |
| Volumes, Trash, "Open With" | a volume is ejected, a file goes to the Trash, a program is offered for a file |
| Disk images | a `.dmg` opens as a volume, and the program dragged out of it starts |

### 4. Darling as the desktop

FreeBSD boots straight into the menu bar and a Finder window. After 3.

### Later

- **Metal** over Vulkan, into the same Wayland surface. Ordinary Cocoa programs
  draw through CoreGraphics and do not need it.
- **aarch64**, once x86-64 is finished.

## Not planned

- **The Chrome sandbox and code signing.** Chrome runs with `--no-sandbox`.
  Neither says anything about compatibility.
- **An AppKit of our own.** It would end the exchange with upstream.
- **Moving to Darwin/XNU, as ravynOS did.** For them compatibility was the whole
  product. Here FreeBSD itself is wanted: jails, ZFS, its drivers.

## How a change lands

1. A change comes with a probe that is red without it and green with it.
2. Changes are folded into a batch that starts at the tip of the trunk. A change
   that turns the batch red is taken out and fixed on its own.
3. The batch runs all guest probes and Chrome. All ten steps: it is merged
   before the next batch is started. The run is judged by the tree, so a
   rewritten history with the same tree needs no second run.

## Rules that were paid for

**Measure before writing code.** Four convincing hypotheses about one hang were
each refuted by a single check.

**What is not translated is silently broken.** Equal names of constants on Linux
and FreeBSD guarantee nothing:

| What | Linux | FreeBSD | Passed through, it meant |
|---|---|---|---|
| `O_CREAT` | 0x40 | 0x200 | `O_ASYNC`: the file was not created |
| `O_APPEND` | 0x400 | 0x8 | `O_TRUNC`: the file was emptied |
| `SIG_BLOCK` | 0 | 1 | `EINVAL`: signals were never blocked |
| `SIGUSR1` | 10 | 30 | the mask hit another signal |
| `ENOSYS` | 38 | 78 | the guest saw `EREMCHG` |
| `sigset_t` | 8 bytes | 16 bytes | the kernel wrote past the guest's object |

**An image is built from this tree or it proves nothing.** A stale image in the
overlay looks exactly like a regression of the branch.

## Upstream

The less this port differs, the cheaper it is to take upstream's GUI work. Most
changes here are FreeBSD-specific. Two fixes stand on their own and concern
Linux too:

- **foundation** — `setPersistentDomain:forName:` called `registerDefaults:` and
  so wrote to the volatile registration domain;
  `removePersistentDomainForName:` cleared `self`, not the named domain.
- **libkqueue** — `evfilt_machport_copyout` checked only `rv < 0`; a `recv()`
  that returned 0 passed for success, and an uninitialised structure was read as
  a notification.

A pull request must say that the fix was tested on FreeBSD only.

## Dated notes

The other files in `docs/` and `build-freebsd/*.md` are records of single
investigations, true on their date. Where a note and the code disagree, the code
is right. `docs/SPEC-*.md` are the contracts of the parts they name.
