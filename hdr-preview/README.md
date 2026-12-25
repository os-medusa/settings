# Native HDR preview

This optional executable is a Settings-owned client, not a display-mode
setter and not an accuracy certification tool. Settings must first confirm a
native PQ route, 10-bit scanout and a stable selected output; it must retain
the child process and revalidate at READY and during the preview, stopping
and reaping it on a changed route/selection/capability, timeout or page close.
It must not infer HDR from the presence of this executable or its messages.

The helper takes exact wl_output.name (v4), integer target peak (100–10000
cd/m²), and effective SDR white (80–500 cd/m², not above peak):

    cutefish-hdr-preview --output DP-1 --peak 1000 --sdr-white 203

This is an internal interface. It expects private stdin/stdout pipes (no
shell or terminal), accepts no startup authorization, and has no SDR fallback.
It verifies a unique output and a PQ/BT.2020 output description, negotiates
color-management v1 (including on a newer XML), accepts only a genuine XR30
SHM format and tags both the PQ source and separate sRGB reference.

Control protocol, ASCII lines:
- READY 1 (child→parent): fullscreen was configured, a tagged black sentinel
  committed, and the surface entered the exact requested output. No bright
  pattern has been committed.
- GO 1 (parent→child): only after parent revalidation. Exactly once.
- SHOWN 1 (child→parent): source buffer submission accepted through a
  Wayland sync barrier. This is **not** presentation feedback or proof of
  panel luminance, connector signaling, native link depth, or HDR accuracy.
- STOP 1 (parent→child) / EOF: terminate and disconnect. Esc or pointer
  press on a preview surface also dismisses. Parent should stop and reap the
  process regardless of whether status was received.

The first phase has a ten-second deadline, GO is awaited for at most five
seconds, and the entire helper lifetime is capped at sixty seconds after
launch (parent must also enforce timeout/termination). Surface migration,
output or required global removal, name/configuration or color description
changes, non-fullscreen/reconfigured dimensions, missing capabilities,
malformed or premature control, and connection failures close the preview.
An asynchronous compositor could still migrate a frame after its commit;
no client can guarantee otherwise. All PQ buffers remain tagged.

The static dark-field pattern contains small BT.2020 primary/secondary
patches (active channels ≤100 cd/m²), near-black and neutral wedges through
the requested peak capped at 1000 cd/m², a near-black code ramp, and an
effective-paper-white stripe. The separately tagged sRGB reference below
allows comparison with compositor-mapped SDR. Never drives full-field peak,
animates, flashes, programs KMS or changes display settings. Stop on
discomfort; not a panel endurance or calibration test.

Build dependencies: C/C++20 compiler, pkgconf, Wayland client/scanner
≥1.23, wayland-protocols ≥1.41; on Arch/Medusa, add wayland to runtime
dependencies and wayland-protocols to build dependencies. The test fixture
additionally uses wayland-server from the Wayland package. No new toolkit,
graphics API or image-decoder dependency. Installation:
CMAKE_INSTALL_LIBEXECDIR/cutefish-hdr-preview; Settings' private
SETTINGS_HDR_PREVIEW_PATH is defined only when the target is built. Build
with -DSETTINGS_ENABLE_HDR_PREVIEW=OFF to disable regardless of dependencies.

Test with BUILD_TESTING=ON, then

    cmake --build build --target hdr_preview_test hdr_preview_wire_test
    ctest --test-dir build -R '^hdr_preview_' --output-on-failure

The wire suite uses a separate process, an injected native Wayland server,
actual socketpair and SHM fd; it is not physical-display qualification.
