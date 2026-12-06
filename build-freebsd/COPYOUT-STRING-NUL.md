# COPYOUT-STRING-NUL — lens-15: string sysctls report strlen+1, not strlen

Lens-15. **Fix + measurement.** Lens-14 (OSPROD-TRACE.md) named the cause of the
`kern.osproductversion` CHECK at CFT+0x18C85B8: `copyout_string` reported the
string `strlen` (6), while XNU string sysctls report the length *including* the
NUL (7). A caller that sizes a buffer from the reported length and then drops the
trailing NUL is one byte short, so `"11.7.4"` reached the guest as `"11.7."` and
the version parser's empty third component tripped the CHECK.

The fix is `build-freebsd/patches/xnu-sysctl-string-nul.patch` (already in the
trunk, series line `xnu xnu-sysctl-string-nul.patch`): `copyout_string` now
reports `strlen(str) + 1`, clamped to the caller's `*out_len`. The patch's code
block carries `START_COPYOUT_STRING_NUL` / `END_COPYOUT_STRING_NUL` sema anchors.

Logs: `$DARLING_BUILD_DIR/chrome-sr-osprobe1.log` (BEFORE, lens-14, PROVENANCE
`git_head=c57bdf016...`) and `$DARLING_BUILD_DIR/chrome-sr-osprobe2.log`
(AFTER, PROVENANCE `git_head=3f78c9c1a3...`, fresh run). The AFTER dylib is
`libsystem_kernel.dylib` md5 `74608959968d0347cf24c28d6dad4a39` (relinked with
both the probe object `sysctl_kern.c.o` and the fixed object `impl/misc/sysctl.c.o`).

## 1. BEFORE (osprobe1, lens-14, out_len=6, "11.7.")

`:28967` / `:28968`, verbatim:

```
OSPROD-PROBE req_len=0 host="11.7.4" host_strlen=6 out_len=6 buf_hex=
OSPROD-PROBE req_len=6 host="11.7.4" host_strlen=6 out_len=6 buf_hex=31312e372e00
```

`buf_hex=31312e372e00` is `"11.7." + NUL` -- the `'4'` is gone. Death at
CFT+0x18C85B8 (`ChromeFW+0x18c85b8`), the lens-13/14 CHECK site.

## 2. AFTER (osprobe2, out_len=7, "11.7.4")

`:28915` / `:28916`, verbatim:

```
OSPROD-PROBE req_len=0 host="11.7.4" host_strlen=6 out_len=7 buf_hex=
OSPROD-PROBE req_len=7 host="11.7.4" host_strlen=6 out_len=7 buf_hex=31312e372e3400
```

`buf_hex=31312e372e3400` is `"11.7.4" + NUL` -- the full value. The size query
now reports 7, the read requests 7, and the guest gets all six characters.

**The death at CFT+0x18C85B8 is gone.** osprobe2 runs past the old CHECK site
(GUEST-EXEC, 49 s) and dies at a new front:

```
ABORT osprobe2 rc=132 frames=libsystem_platform.dylib+0x2cc5=__os_unfair_lock_lock_slow+0x285
  > libsystem_platform.dylib+0x2ec7=_os_unfair_lock_lock_with_options+0x107 > ChromeFW+0x161e42 ...
```

The new front is an `os_unfair_lock` slow path (the ulock work already tracked),
not the version CHECK -- that is the next lens's measurement.

## 3. Audit: every `copyout_string` caller in the emulation tree

All callers forward the guest's `old`/`oldlen` pair straight to `copyout_string`
and return; none post-processes the reported length under the old `strlen`
assumption. The fix (report `strlen+1`, clamp to `*out_len`) is therefore safe
for every one, and is what the guest's XNU-style sysctl consumers expect.

| Caller | Site | Pattern | Verdict |
| --- | --- | --- | --- |
| handle_ostype / osrelease / version / osversion | sysctl_kern.c:169,177,185,193 | pass-through old/oldlen | safe |
| handle_hostname / domainname | sysctl_kern.c:216,233 | pass-through | safe |
| handle_osproductversion | sysctl_kern.c:366 | pass-through (+probe) | safe -- the fix's target |
| handle_machine | sysctl_hw.c:193 | pass-through | safe |
| handle_vendor / brand_string / family / model / stepping | sysctl_machdep.c:19,51,66,159,245 | pass-through | safe |
| copyout_int | sysctl_machdep.c:137 | 64-byte tmp, pass-through to_copy_length | safe -- strlen+1 <= 64 |
| handle_name (sname) | sysctl_unspec.c:66 | pass-through | safe |

No caller relies on the old `strlen` semantics; no additional code change.

## 4. Pipeline note (not fixed here)

The series already lists `xnu-sysctl-string-nul.patch`, so a full `apply-patches`
build applies the fix automatically -- there is no apply-patches gap for it. The
relink path (this lens) compiles the named objects from the working tree, so the
patch was applied to `src/external/xnu` by hand before relinking.
The apply-patches pipeline debt is tracked separately and is **not** touched in
this branch.

## 5. Mini guest probe

`macos-version-parse-probe` (PROBE-OK) is the isolated form of the same lookup;
its run is deferred (the full CFT run above is the in-situ measurement).