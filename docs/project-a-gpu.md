# Project A (Windows 10 Mobile "ArcadiaArm", Android 4.4.4) - graphics

Found by static analysis only (nothing was run on a device): `tools/armdis.py` (Capstone, resolves literal pools / PC-relative strings),
`tools/extract_ops.py` (opcode + payload size + sync flag of every `*_enc` function), baksmali for the odex files.

## What the image is
`microsoft_ms_projecta_mainos_cbs_*.cab` -> `aow.wim` (WIM image 1) -> a complete 4.4.4 / API 19 tree. There is **no SystemUI** and the only
launcher is Microsoft's `Home.apk`. Windows is the window manager: every Android app gets its own display / composition surface on the host.

## Why SurfaceFlinger died
Graphics is not a plain goldfish pipe. `libsurfaceflinger.so`, `libgui.so`, `libEGL_hyperv.so`, `gralloc.hyperv.so`, `hwcomposer.hyperv.so`
all link `libOpenglSystemCommonHyperv.so` (`HostConnection`). Its transport is `AppProxyChannelAdssPushBuffer`: it asks the
`runningapptable` binder service (`IRunningAppTable.createChannelForPid(pid, "GLRender", ...)`) for a channel, and the RAT can only create
channels the host proxy *claims*. "GLRender" was not in the claimed list (`g_adss_reasons`), so the RAT answered "the proxy is not
registered with the RunningAppTable", `HostConnection::get()` returned null and SurfaceFlinger dereferenced it. Even with the name claimed the
returned descriptor was a bare socket, and the first `ioctl(0x220053)` on it failed with ENOTTY ("Allocate shared buffer FAILED").

## The channel (AdssOglClient)
See the header comments of `native/guestshim/adss_gl_core.h` (shared buffer layout, ring, sync protocol, rc payloads) and `adss_gl.h`
(ioctl numbers 0x220037/3b/53/5b/5f/67/6b, epoll(EPOLLPRI) handling, the token). The `/dev/adss` numbers are NT `CTL_CODE(0x22, fn, METHOD_NEITHER)`.

renderControl command table (ids and payload sizes extracted, `X` = sync with reply):

| id | name | payload | | id | name | payload |
|---|---|---|---|---|---|---|
| 10000 | GetRendererVersion | 0 X | | 10012 | CommitSurfaceTransaction | 80 |
| 10001 | GetEGLVersion | 16 X | | 10013 | SwapBuffers | 4 X |
| 10002 | QueryEGLString | var X | | 10014 | CreatePBufferSurface | 12 X |
| 10003 | GetGLString | var X | | 10015 | EglDestroySurface | 4 |
| 10004 | GetNumConfigs | 8 X | | 10016 | CreateCompositionSurface | 12 X |
| 10005 | GetConfigs | var X | | 10017 | RemoveCompositionSurface | 4 |
| 10006 | ChooseConfig | var X | | 10018 | ProduceGraphicBuffer | 8 X |
| 10007 | GetFBParam | 4 X | | 10019 | ConsumeGraphicBuffer | 12 X |
| 10008 | CreateContext | 12 X | | 10020 | ConsumeGraphicBufferDirtyRegion | 28 X |
| 10009 | DestroyContext | 4 | | 10021 | AllocGraphicBuffer | 28 X (first arg: 64-bit section handle) |
| 10010 | CreateWindowSurface | 8 X | | 10022 | FreeGraphicBuffer | 4 |
| 10011 | MakeCurrent | 12 X | | 10023 | GlEGLImageTargetTexture2DOES | 4 X |

`rcGetFBParam` ids (from `hwcomposer.hyperv.so`): 1 width, 2 height, 3 xdpi, 4 ydpi, 5 vsync period (ns).
Opcodes 10000-10011 keep goldfish's numbering; 10012+ are Microsoft's (graphic buffers live on the host, compositing is done by Windows).

## Implemented
* "GLRender" claimed as a channel the proxy serves; the channel is a SEQPACKET pair as before.
* Guest side of the ADSS channel (`adss_gl.h`: ioctls, sections as memfd, EPOLLPRI redirect, shared-memory handles) and one host thread per
  client process that consumes the ring (`adss_gl_core.h`).
* **GLES2 execution** (`adss_gl2.h`, `adss_gl2_tab.h`): the firmware's goldfish-style wire (opcodes 2048..2255) is re-encoded for the open GL
  bridge host. The table is generated (`tools/gen-gl2-xlate.py`) from the encoders, the Khronos signatures and the bridge's own `g_api.h`; the
  generator cross-checks every constant payload size and reply count (156 of 157 functions, the one left is `glFramebufferTexture3DOES`).
  Hand written: `glShaderString`, client side vertex arrays (`glVertexAttribPointerData` + draws -> `OP_DRAW_CLIENT`), `glDrawElements*`,
  `glVertexAttribPointerOffset`, `glFinishRoundTrip`, `glGetCompressedTextureFormats`.
* **Surfaces, buffers, drawing** (`adss_gl_rc.h`): `rcCreateContext / MakeCurrent / Create*Surface / ProduceGraphicBuffer / SwapBuffers` run on the
  bridge; a swap reads the frame back (`OP_SWAP_FMT`) into the graphic buffer's memory. `rcAllocGraphicBuffer` registers the buffer in a file all
  processes map (`/dev/aemu_adssgl`: id -> owner pid + memfd, others reach the pixels as `/proc/<pid>/fd/<fd>`). SurfaceFlinger's
  `rcConsumeGraphicBuffer` puts the buffer on `/dev/graphics/fb0` (nearest neighbour to the screen size, the screen's pixel layout, FBIOPAN_DISPLAY).
* `adss_br.h`: the bridge client (HELLO, caps probe, stream). The shim talks to `/dev/socket/aemu_gl` like `libGLES_aemu.so` does.

## Checked
* `native/guestshim/tests/adss_gl_test.c`: the ring protocol, against a model of the client's arithmetic.
* `native/guestshim/tests/run-exec.sh` (`adss_gl_exec_test.c`): firmware-format commands -> ring -> translator -> the real bridge host on Mesa
  llvmpipe: shaders compile and link, a client array draw and a VBO + index draw run with `glGetError() == 0`, the frame lands in the graphic
  buffer, a composition surface consumes it onto a stand-in fb0.
* The whole shim builds with `build-zig.sh`. Nothing was run in the emulator: the layouts are read off the firmware, not observed.

## Not done / unknown
* GLES1 (`libGLESv1_enc.so`, opcodes 1024+) is dropped with a log line: the bridge host has no fixed function pipeline, `gles1.h` of the
  guest driver would have to be reused.
* `rcCommitSurfaceTransaction` has no caller in the firmware; `rcGlEGLImageTargetTexture2DOES` (EGLImage textures, video) answers 0 and does nothing.
* Compositing shows the most recently consumed buffer full screen. Windows decides placement of several apps; here the last one wins.
* Unverified guesses: the third argument of `rcConsumeGraphicBuffer`, the second of `rcCreateWindowSurface`, `rcCreateContext`'s version
  values, the 0 answers of Produce/Consume. The first calls of every command are logged (`AdssGL <name>` in logcat) with their raw payload.
* Reading another process' buffer needs `/proc/<pid>/fd/<fd>` to be openable (same host uid, dumpable): if not, `AdssGL cannot open another
  process' buffer` is logged and Consume answers -1.
* The host thread holds the shim lock while it waits for the bridge, so a slow GL call stalls the other channels of that process.
* SystemUI does not exist in this image; `Home.apk` is the only launcher.
