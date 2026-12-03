# Vulkan bridge

A real Vulkan for 64-bit guests of Android 7.0+ on the 64-bit engine, built like the [OpenGL bridge](open-gl-bridge.md): a driver in the
guest serialises every call over a socket, a host in the app plays them on the phone's own `libvulkan.so`.

```
guest program -> Android's libvulkan (loader) -> vulkan.default.so (native/vkbridge/guest.c)
                      /dev/socket/aemu_vk  (wire.h: 4-byte units, one connection per guest process)
app: libaemuvk.so (native/vkbridge/host.c, VkHost.kt) -> the phone's libvulkan.so -> GPU
```

## What it is
* `gen.py` reads the Khronos registry (`vk.xml`, Vulkan-Headers 1.4.369; not committed) and writes `g_ops.h g_codec.h g_guest.h g_host.h`:
  123 commands, 88 structures. `python3 gen.py /path/to/vk.xml`. The output is reproducible (the committed files are exactly what it writes).
* `guest.c`: the Vulkan 1.0 driver (all 121 of its device commands: Android's loader fails `vkCreateDevice` when one is missing) and the Android HAL module (`HMI`). Calls that return nothing are batched; mapped memory has a shadow copy
  that is sent to the host before a submit and pulled back after a fence / idle / invalidate (everything up to 1 MiB, anything host-cached,
  anything the program invalidates). Sparse resources, layers and the phone driver's extensions are not offered; the API version is clamped to 1.0. What it does offer: the device extension
  `VK_ANDROID_native_buffer` (swapchains) and four instance extensions that only stand for Vulkan 1.1's physical-device queries (next section).
* `host.c`: one thread per connection, an id <-> handle table with kind checks, objects are destroyed with their parents and when the
  connection ends (a guest that dies without cleaning up leaves nothing behind), JNI start/stop.

## Build
```
sh native/vkbridge/build-host-zig.sh     # app/src/main/jniLibs/arm64-v8a/libaemuvk.so
sh native/vkbridge/build-guest-zig.sh    # assets/engines/vulkan/{arm64,x86_64}/system#lib64#hw#vulkan.default.so and {arm32,x86}/system#lib#hw#vulkan.default.so
```
zig cc only (`pip install ziglang`), no NDK; stand-in libc / libdl / liblog carry the LIBC version tag bionic expects, as in the GL bridge.
Needs `libvulkan-dev` for the headers.

## Test (desktop, no phone)
```
sudo apt-get install glslang-tools mesa-vulkan-drivers libvulkan-dev
bash native/vkbridge/tests/run-desktop.sh           # add --asan for AddressSanitizer + UBSan on host, driver and client
```
`tests/e2e.c` is the guest application: it loads the driver and checks what Mesa's lavapipe really computes through the bridge - a compute
dispatch (small and 16 MiB, whole and partial updates, with and without invalidate), transfers (fill / update / copy), an offscreen render pass
with a graphics pipeline and dynamic state, fences, error results coming back, four devices on four threads, and a client that vanishes
without cleaning up. `tests/robust.c` is a hostile guest: traffic before the hello, wrong protocol / hash, oversized headers, unknown opcodes,
cut-off messages, ids of the wrong kind / destroyed / never made, out-of-range and overflowing memory transfers, huge counts, every valid
message cut at every length and with every 4-byte unit replaced by awkward values, and random bytes behind every opcode. After each, the host
must still answer a new connection.

What the robustness test found, all fixed in the generator / host:
* `vkFreeMemory` did not remove the id: a second free reached the driver (double free) and a memory transfer to freed memory wrote through a mapping that was gone.
* an id of 0 was taken as VK_NULL_HANDLE for dispatchable handles, which the loader dereferences; handles, structures and output pointers the registry
  does not mark `optional`, and arrays with a count but no pointer, are now refused (the call gets VK_ERROR_INITIALIZATION_FAILED / is dropped);
* array sizes read from a count pointer or a structure the guest had not sent.

## In the app
Opt-in, because it has not met a real phone yet: the **Vulkan renderer** switch in the VM settings (right under Phone GPU; also in the app
settings as a default for new systems) makes `VulkanBridge` copy the driver to `vendor/lib64/hw/vulkan.default.so` (`system/lib64/hw/` below Android 8.0: from 8.0 on the loader opens it from the sphal namespace, which does not see /system), set `ro.hardware.vulkan=default`, and start `VkHost` on
`dev/socket/aemu_vk` when the VM starts (needs the GPU option, a 64-bit tree of API 24+, 64-bit engine; ARM64 and x86-64 guests). Without the switch
the driver is removed again and the guest behaves as before. The log line is `Vulkan bridge (arm): ok` or why not.

## Vulkan 1.1's physical-device queries (what Android's loader needs of a 1.0 driver)
Android's loader tells every program that the instance is 1.1 or newer, whatever the driver is (on the Android 17 guest an app's probe printed `loader=1.4.0 ...
instanceApi=1.1.0` over a device of API 1.0.0). Programs then call `vkGetPhysicalDeviceProperties2`, `...Features2` and so on, and the loader forwards them to the
driver's function of that name - or of the `_KHR` name when the driver instance has `VK_KHR_get_physical_device_properties2` - without checking that the driver has it.
A driver with neither is called through a null pointer. **That was the crash on the first phone run**: Chrome's GPU process (`CrGpuMain`) and a Vulkan sample app died
with pc 0 called from `libvulkan.so` `vulkan::driver::GetPhysicalDeviceProperties2+56` / `GetPhysicalDeviceFeatures2+56` (`aemu_crash.log`: the same two offsets in
every dump), and Chrome then aborted with "Timed out waiting for GPU channel". Enumerating the device worked (the probe apps listed it), which is why the bridge looked healthy.

`guest.c` now answers, under the core and the `_KHR` names: `GetPhysicalDeviceProperties2`, `Features2`, `FormatProperties2`, `ImageFormatProperties2`,
`QueueFamilyProperties2`, `MemoryProperties2`, `SparseImageFormatProperties2`, `GetPhysicalDeviceExternalBufferProperties`, `...ExternalSemaphoreProperties`,
`...ExternalFenceProperties` and `EnumeratePhysicalDeviceGroups` (every device a group of its own); and lists the instance extensions
`VK_KHR_get_physical_device_properties2` (2), `VK_KHR_external_{memory,semaphore,fence}_capabilities` (1). Each function is built on the 1.0 call: the 1.0 part is filled in and
chained structures are left as the program made them (the driver shows no extension of the phone's driver, so there is nothing of theirs to fill in); no external handle
type is supported (`ImageFormatProperties2` answers `VK_ERROR_FORMAT_NOT_SUPPORTED` for one). Nothing here is sent to the host. `tests/e2e.c` (`vk11_case`) fails on a
driver without them, exactly the way the phone did. The device-level Vulkan 1.1 commands (`vkBindImageMemory2`, `vkGetDeviceQueue2`, ...) are still not offered: the device
shows API 1.0, so a program that follows it does not call them.

## Showing frames (swapchains)
Android's loader implements `VK_KHR_surface` / `VK_KHR_android_surface` / `VK_KHR_swapchain` itself, on top of one device extension of the driver,
`VK_ANDROID_native_buffer`, which `guest.c` offers (and nothing else). What the driver does for it:
* `vkCreateImage` with a `VkNativeBufferANDROID` in the pNext (a gralloc buffer the loader dequeued): the image is made on the host with memory of its own
  (and `TRANSFER_SRC` added; the loader never binds memory to such an image); the guest keeps buffer handle, stride and size.
* `vkGetSwapchainGrallocUsage(2)ANDROID`: software read / write plus texture, render target and composer (`0x933`, what the GL bridge asks of a window).
* `vkAcquireImageANDROID`: takes and closes the fence fd, then signals the loader's semaphore / fence with an empty submit.
* `vkQueueSignalReleaseImageANDROID` (the loader's `vkQueuePresentKHR` ends here): `VKB_OP_PRESENT` - the host waits for the semaphores, copies the image into
  a host-visible buffer (layout PRESENT_SRC -> TRANSFER_SRC -> PRESENT_SRC, one buffer per device kept between frames) and answers with the pixels;
  the guest writes them row by row (stride in pixels) into the gralloc buffer, from where SurfaceFlinger composes the window. The fence it returns is -1.
  Formats: R8G8B8A8 and B8G8R8A8 (UNORM / SRGB); the bytes go as the image has them, no conversion.
* The host answers a present only for an image it made itself, bound to memory, with TRANSFER_SRC, 2D, one sample, of those formats, on a queue of the same device;
  anything else gets VK_ERROR_INITIALIZATION_FAILED and the connection goes on.
* Writing into the buffer: the engine's gralloc handle (fd, magic 0x3141592, size, offset, base: `grallocwrap/note.h`) has the buffer mapped in the process
  already - `base`, else the fd is mapped; any other gralloc: the module's `lock` (`hw_get_module("gralloc")`, the way for 7.x firmware).
A frame costs a read-back (8 MB for 1080p RGBA) over the socket, like the GL bridge's `OP_SWAP`.

`tests/e2e.c` plays the loader: a gralloc handle of the engine's layout around a malloc'ed buffer wider than the image (padding and tail checked to stay
untouched), three images, seven frames of acquire -> draw a triangle with a changing background -> release, in RGBA and BGRA, with a fence fd that must be
closed, plus the refusals. `tests/robust.c` sends presents that are malformed, of the wrong objects, of images without memory / usage / format.

## Not done
* **Never run with Android's loader, SurfaceFlinger or a firmware's gralloc.** The swapchain code follows Android's `vk_android_native_buffer.h` (spec version 5
  functions; structure prefix `sType, pNext, handle, stride, format, usage`), and the desktop test imitates the loader, but how a particular firmware's loader
  and gralloc behave is not known: the first thing to look at on a phone is the log (`aemu-vk:` lines: "a frame is dropped: ..." says the gralloc is not one
  the bridge can write to) and whether `ro.hardware.vulkan=default` finds the HAL.
* The gralloc paths other than the engine's (module `lock`) are compiled for Android only and not exercised.
* Vulkan 1.1+ on the device (pNext chains, the device-level 1.1 commands), pipeline-cache data, events, queries, RGB565 / 16-bit float swapchains, 32-bit guests, `VK_KHR_incremental_present`.
* Frames are read back and copied; memory sharing with the GL bridge's host buffers (the engine's "host buffer of the same number") is not used.
* Real memory sharing instead of the diff-based shadow copy; coherent, uncached host memory above 1 MiB is not pulled back after a fence by itself.
* The host runs in the app's process: the checks stop a guest from crashing it through the wire format, but not through Vulkan calls that are valid on the
  wire and invalid for the API. Moving the host into its own process would contain that.
* The Kotlin side was not compiled in this session.

## GPU identity
The guest is told the GPU is the one of the chip the VM reports (VM settings > SoC; the same chip the GL bridge's GL_RENDERER comes from): `VkIdentity.of(gpuVendor, gpuRenderer)` gives the
deviceName, vendorID, deviceID, deviceType (and for Adreno the driver version), `VkHost.identity` hands them to `host.c`, which changes them in every `vkGetPhysicalDeviceProperties` answer
(`HOST_FIX` in `gen.py`). Everything else (API version, limits, features, memory, pipeline cache UUID) is the phone's: its GPU does the work. A chip whose GPU has no Vulkan driver (Adreno < 500,
Mali-T / Mali-4xx, PowerVR SGX / Series 6, Tegra 2-4, Intel Atom) and the Host chip have no identity: the phone's own is shown. Vendor IDs and names are the real ones; device IDs are best-effort
(see `VkIdentity.kt`).

## hwui
On the 64-bit engine, Android 10+, hwui used to be forced to `skiagl`. With the Vulkan bridge up (the setting on and the host listening) it is `debug.hwui.renderer=skiavk` and `ro.hwui.use_vulkan=true`
(`VulkanBridge.hwuiVulkan`). The driver is Vulkan 1.0 with one device extension, so hwui may not be able to start on it (it wants 1.1, AHardwareBuffer external memory, ycbcr conversion), and every frame
is read back over the socket; a file named `hwui-gl` in the VM's folder keeps Skia over GL while the bridge stays on for programs.


## 2026-12-02: the guest driver shows Vulkan 1.1 on Android 9+ (1.0 on Android 7 / 8)

A phone log (Android 17 guest) showed `HWUI: Failed to initialize Vulkan: Physical device Vulkan version < 1.1` and an abort in `RenderThread::requireVkContext`,
in a loop: hwui (VulkanManager) requires a 1.1 device, and the driver clamped `apiVersion` to 1.0. hwui enables the extensions it knows only "if present", so the
version was the gate.
* `guest.c` `vk_level()`: reads the guest's `ro.build.version.sdk`; API >= 28 -> `VK_API_VERSION_1_1`, else 1.0 (also when the property cannot be read). Used by
  `vkGetPhysicalDeviceProperties(2)` (the phone's driver version is shown when it is lower) and `vkEnumerateInstanceVersion`.
* Vulkan 1.1 device commands added (all 16): `vkBindBufferMemory2`, `vkBindImageMemory2`, `vkGet{Image,Buffer}MemoryRequirements2`, `vkGetImageSparseMemoryRequirements2`,
  `vkTrimCommandPool`, `vkGetDeviceQueue2`, `vkGetDeviceGroupPeerMemoryFeatures`, `vkCmdSetDeviceMask`, `vkCmdDispatchBase`, `vkCreate/DestroySamplerYcbcrConversion`
  (refused: no ycbcr), `vkGetDescriptorSetLayoutSupport`, `vkCreate/DestroyDescriptorUpdateTemplate`, `vkUpdateDescriptorSetWithTemplate` (done in the guest, as
  `vkUpdateDescriptorSets`), plus the `_KHR` names of the ones that have them.
* Properties2 / Features2 clear the Vulkan 1.1 structures a program chains (multiview, subgroup, ID, ycbcr ...) so they read "not there".
* `build-guest-zig.sh` links `__system_property_get`; both guest drivers were rebuilt. `tests/run-desktop.sh` reads `VKB_TEST_SDK` (default 34) for the level; `e2e.c` expects
  1.1 for >= 28 and 1.0 below, and checks the 16 commands. Passes with `VKB_TEST_SDK=34` and `=26`.
* Not verified: no phone run. What hwui does next on this driver is unknown (AHardwareBuffer external memory and ycbcr are still not offered; hwui enables them only if present).
  `hwui-gl` in the VM's folder still keeps Skia over GL if hwui crash-loops on the next gate.
* Known, older than this change: the desktop suite fails intermittently (`e2e.c:522 vkCreateInstance -> -4`, about 1 run in 8 on the original source too).

## 2026-12-02: shared memory instead of a shadow copy

Host-visible memory is now really shared: a memfd made by the guest, mapped in the guest and (fd sent with SCM_RIGHTS) in the host, imported into the phone's
Vulkan as the device memory (VK_EXT_external_memory_host). Writes by the program are what the GPU reads and the other way round; the old scheme (shadow, block
diff, MEM_WRITE / MEM_READ) remains as the fallback for anything that cannot be imported. Details and what is untested: `native/vkbridge/STATUS.md`.
`AEMU_VK_TRACE_SHARE=1` on the host logs each shared allocation (`logcat -s aemu`), `AEMU_VK_NOSHARE=1` turns it off.

## 2026-12-02: ycbcr conversion; AHardwareBuffer not possible yet

`vkCreateSamplerYcbcrConversion` and a conversion in a sampler's / view's pNext are carried; the host enables `samplerYcbcrConversion` on the device when the phone has
it and the guest reports it in Features2 (`AEMU_VK_NOYCBCR=1` on the host: a phone without). Disjoint-plane images are refused. AHardwareBuffer external memory is not
offered: a guest buffer is CPU-linear gralloc memory, and an image cannot be put over it without phone-side allocation. The reasons and what it would take are in
`native/vkbridge/STATUS.md`.

## 2026-12-03: 32-bit drivers (Android 8.0+)

`build-guest-zig.sh` also builds the driver for the 32-bit side of a guest: `engines/vulkan/arm32/system#lib#hw#vulkan.default.so` (armeabi-v7a: Thumb-2, softfp, VFPv3-D16, no NEON)
and `engines/vulkan/x86/system#lib#hw#vulkan.default.so` (i686, SSSE3, `-mstackrealign`). The wire format was already ABI-independent (4-byte units), and `guest.c` had the
32-bit branches of the HAL structs; what a 32-bit build still needed is in `guest.c` under `AEMU_BIONIC32`: musl's 32-bit `off_t` / `time_t` are 64-bit while bionic's plain
`mmap` / `ftruncate` / `clock_gettime` are not, so the driver calls `mmap64`, `ftruncate64` and `clock_gettime` with bionic's timespec by their own prototypes (and `dlsym` by its plain
name: musl sends it to `__dlsym_time64`); a map of 4 GB or more is refused instead of letting `(size_t)` wrap. The 64-bit drivers are byte-identical to before.

`VulkanBridge` installs the 32-bit driver only on **Android 8.0 and newer** (`MIN_API_32`; the 64-bit one still from 7.0), next to the 64-bit one in a tree that has both sides, or alone in a
32-bit-only tree: `vendor/lib/hw/vulkan.default.so` (`system/lib/hw/` when the tree has no `vendor/lib`). ARM firmware gets arm32, x86 and x86-64 firmware (whose 32-bit side runs on qemu-i386) get x86.
Android 7.x: the 64-bit driver alone, and a 32-bit-only 7.x tree none.

`sh native/vkbridge/tests/run-desktop.sh --m32` builds the driver and the test application as 32-bit programs and runs the whole suite against the 64-bit host (a 32-bit guest
talking to a 64-bit host): all pass. The ARM and Android-linked builds are not run: the arm32 call sites were checked in the generated assembly (64-bit offsets in `r2:r3` / the 8-aligned stack pair),
and nothing ran on a phone.
