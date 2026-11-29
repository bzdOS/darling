# Second-window abort front: symbolization of the SIGABRT (step 1)

Run `chrome-sr-vis4b1.log` (overlay md5 5017cb8aae1cc717a7c4791e27ea1f11) reached
`ORDERFRONT-PROBE: create t=0s visible=1 occlusion=2 windows=1`, then died at
`t=13s` with `GUEST-EXIT status=0x6`.

## Two FATAL blocks, one abort

The log carries two `FATAL signal 6` blocks. The first (code=65543) is the real
abort; the second (code=65537) is the re-raise on the same thread.

First block guest chain (from `guest-abort-symbolize.sh`, nearest symbols):

```
_abort+0x145
  <- libsystem_malloc.dylib _malloc_report+0xbb
  <- libsystem_malloc.dylib _malloc_vreport+0x2e9
  <- libsystem_malloc.dylib _free+0x25d
  <- ChromeFW+0x7e44d5
  <- ChromeFW+0x3c7338e   [Tutorial. | .IPHLinkClicked | .StartedFromWhatsNewPage]
  <- ChromeFW+0x1e39f09
  <- ChromeFW+0x1ed2675
  <- ChromeFW+0x1ed2365   [raw_hash_set.h | "%s called on invalid iterator..."]
  <- ChromeFW+0x2bcf668
  <- ChromeFW+0x2bcea51   [net_error | std::get: variant is valueless]
  <- ChromeFW+0x2bc1270
  <- ChromeFW+0x2668da5
  <- ChromeFW+0x2789521   [WebContentsImpl::WasHidden]
```

So the aborter is **heap corruption detected by malloc inside `_free`**, on the
font-rendering path of the toolbar web view (`webui_toolbar_web_view.cc` appears
in the second block's ChromeFW+0x384e556 frame). The guest prints, right before
the abort:

```
chrome-macho[40402:0] No font found for name Helvetica
chrome-macho[40402:0] convertFont:toHaveTrait: failed, Helvetica-Bold 16777216
CGRectApplyAffineTransform STUB
```

The only font file in the overlay is `System/Library/Fonts/AnthropicSans.ttf`;
the AppKitExtras font shim hardcodes `Helvetica` / `Helvetica-Bold`. The guest's
text path asks for a face that does not resolve, and the free of the
half-built font object corrupts the heap.

## The task's listed offsets (second block, code=65537)

The 8 offsets in the dispatch (0x1ee85af 0x209ba6e 0xa815d2 0x11f1d80 0x25c8bab
0x11c8ffd 0x11c8ece 0xc81088) are the re-raise block's return addresses. Resolved
against the CFT image (base 0xe9628556000) with the cstring window:

```
ChromeFW+0x1ee85af  (no cstring refs; /dev/null nearby)
ChromeFW+0x209ba6e  trace-process-track-uuid
ChromeFW+0xa815d2  (none)
ChromeFW+0x11f1d80  ThreadPool_RunTask
ChromeFW+0x25c8bab  WorkerThread born | WorkerThread active
ChromeFW+0x11c8ffd  unknown tag in OriginatingProcessId
ChromeFW+0x11c8ece  unknown tag in OriginatingProcessId
ChromeFW+0xc81088  expected  |  for
```

These are worker-thread / tracing return addresses, not a CHECK site: the
re-raise block is the same heap-corruption abort seen from a thread-pool worker.

## Conclusion

The second-window path now works (visible=1, windows=1). The remaining death is a
heap corruption in `_free` on the font path, because the guest asks for Helvetica
and the overlay ships only AnthropicSans. Fix belongs in the font shim (make the
guest's font request resolve to an existing face), not in the registry/trap chain.