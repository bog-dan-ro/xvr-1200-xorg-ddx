# xorg-video-wildcat

Out-of-tree Xorg DDX for Sun XVR-1200 / 3Dlabs Wildcat 4, using EXA with
DRI3/Present on the existing Wildcat DRM/KMS uAPI.

This repository will contain all DDX source, the X-independent `libwildcat`
BO/submission wrapper, native Blade microbenchmarks, the deterministic Qt6/X11
workload, trace parsers, and regression tests.  Source is maintained here;
builds and target tests run natively on `blade`.

Blade currently provides x11perf 1.7.0, xdpyinfo 1.4.0, xvinfo 1.1.6, and
xrestop 0.6.  Their prescribed smoke, capability-snapshot, and resource-leak
roles are documented in Phase 2.3 of the plan; x11perf is not an application
performance metric.

The evidence-backed phased plan and current capability matrix are in
[`../findings/exa_dri3_xorg_ddx_plan_2026-08-03.md`](../findings/exa_dri3_xorg_ddx_plan_2026-08-03.md).
Durable logs and measurement reports stay under the parent project's
`findings/ddx/` tree.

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
The measured decisions, perf attribution, and accepted kernel scanout byte-
conversion optimization are recorded in
[`../findings/ddx/phase4_upload.md`](../findings/ddx/phase4_upload.md) and
[`../findings/ddx/final_hook_order.md`](../findings/ddx/final_hook_order.md).
