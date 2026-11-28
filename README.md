# xorg-video-wildcat

Out-of-tree Xorg DDX for Sun XVR-1200 / 3Dlabs Wildcat 4, using EXA with
DRI3/Present on the existing Wildcat DRM/KMS uAPI.

Report all XVR-1200 Xorg driver issues in the [Sun issue tracker](https://github.com/bog-dan-ro/sun/issues).

This repository will contain all DDX source, the X-independent `libwildcat`
BO/submission wrapper, native Blade microbenchmarks, the deterministic Qt6/X11
workload, trace parsers, and regression tests.  Source is maintained here;
builds and target tests run natively on `blade`.

Blade currently provides x11perf 1.7.0, xdpyinfo 1.4.0, xvinfo 1.1.6, and
xrestop 0.6.  Their prescribed smoke, capability-snapshot, and resource-leak
roles are documented in Phase 2.3 of the plan; x11perf is not an application
performance metric.

The implementation starts in the [driver entry point](src/wildcat_driver.c) and
the [libwildcat API header](include/wildcat/wildcat.h). The parent project's
*The Linux reference stack* chapter, section 13.7, records the phased plan and
capability matrix.

Defaults (no `xorg.conf` needed): Xorg autoconfiguration loads this driver
through the installed `xorg.conf.d/10-wildcat.conf` OutputClass (it matches the
`wildcat` DRM driver by name; Xorg's own PCI table would pick `glint`).  The
production option set is the default: EXA driver pixmaps with DRI3 PRIME
import/export, the authenticated primary-node DRI3 open the Wildcat submission
ABI needs, the DRI2 AIGLX provider, hardware Present (real DRM MSC/vblank and
synchronous full-screen flips), the 32x32 hardware cursor, and `ScanoutDirect`
for exactly screen-sized native GL windows.  The authoritative-shmem Upload,
Solid and Copy engine hooks remain opt-in (`Option "AccelUpload"`,
`"AccelSolid"`, `"AccelCopy"`): all are correct, none passed the application
performance gate against the DirtyFB path.  The complex Qt6 workload covers
widgets and modeless dialogs, a virtual million-row table model, a real
100,000-item `QGraphicsScene`, scrolling, resizing, and mixed interaction.

In the measured classic EXA comparison, the mixed Qt sample took 4.894 s with
the shadow path and 5.361 s with the engine hooks enabled. Scanout upload was
the largest driver hotspot in the copy regression profile. Use the
[complex Qt6 comparison script](tests/xorg/run_phase4_complex.sh) to run the
workload. Section 5.17 of the parent project's *The 2D engine* records the
measurements and the kernel scanout byte-conversion optimization.

With kernel `dual_head=1` (ABI 1.113 feature `DUAL_HEAD`), use Xorg's
`modesetting` driver and `Option "AccelMethod" "none"`. The Wildcat DDX refuses
this topology before setting up its single-head engine and presentation paths.
Dual head is 2D-only; software GL rendering is available through modesetting.
