# xserver-xorg-video-xvr-1200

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

The native NoAccel KMS DDX and reusable BO/DirtyFB layer pass Gate 1.  The
authoritative-shmem Upload, Solid, and Copy hooks remain opt-in experiments:
all are correct and engage in native release runs, but none passes the
application and per-bucket performance gate.  The complex Qt6 workload covers
widgets and modeless dialogs, a virtual million-row table model, a real
100,000-item `QGraphicsScene`, scrolling, resizing, and mixed interaction.
The measured decisions, perf attribution, and accepted kernel scanout byte-
conversion optimization are recorded in
[`../findings/ddx/phase4_upload.md`](../findings/ddx/phase4_upload.md).
