# Native Sway Directional Motion Blur — Cursor & Windows

## 1. Source tree and exact versions

| Component | Version / commit | Location |
|---|---|---|
| Sway (SwayFX-Enhanced) | `0.5.3-enhanced.1`, based on Sway `1.11.0` | root `sway/`, `include/sway/` |
| wlroots (bundled) | `0.19.0`, commit `13a62a23` | `subprojects/wlroots/` |
| scenefx (bundled) | `0.4.1-enhanced.1`, commit `33b6837` | `subprojects/scenefx/` |

Sway creates the renderer with `fx_renderer_create()` (`sway/server.c:328`) and the
scene with scenefx's `wlr_scene_create()` (`sway/tree/root.c:30`). Consequently
`wlr_scene_output_build_state()` / `wlr_scene_output_needs_frame()` resolve to
**scenefx's** implementations, not wlroots'.

**wlroots needs ZERO modifications.** In wlroots 0.19, `struct wlr_output_cursor`
(its `texture`, `src_box`, `width/height`, `hotspot_x/y`, `x/y`, `visible`, `enabled`
fields) and `struct wlr_output::cursors` are public in
`subprojects/wlroots/include/wlr/types/wlr_output.h`, and
`wlr_output_lock_software_cursors()` is public. The only subproject changes are
minimal additions to the bundled `scenefx` renderer to expose a directional-blur
GLSL shader on the existing software-cursor draw call.

## 2. Cursor movement → rendering lifecycle (actual call chain)

1. `sway_cursor_create()` (`sway/input/cursor.c:1065`) creates `struct wlr_cursor`,
   attaches `root->output_layout`, and registers all `wlr_cursor->events.*`
   listeners. `seat_configure_xcursor()` (`sway/input/seat.c:1006`) creates the
   `wlr_xcursor_manager` and loads it for every output scale.
2. Pointer motion: `handle_pointer_motion_relative()` / `_absolute()`
   (`sway/input/cursor.c:336,346`) → `pointer_motion()` (`:302`) →
   `wlr_cursor_move()` (`:331`) → `seatop_pointer_motion()` →
   `seatop_default.c:715 handle_pointer_motion()` (focus, `wlr_seat_pointer_notify_motion`).
3. Cursor image selection: `cursor_set_image()` (`:985`) → `wlr_cursor_set_xcursor()`
   or `wlr_cursor_unset_image()`; `cursor_set_image_surface()` (`:1008`) →
   `wlr_cursor_set_surface()`. `wlr_cursor` creates/updates one `wlr_output_cursor`
   per output (`types/wlr_cursor.c:657 cursor_update_outputs()`).
4. wlroots chooses hardware vs software cursor:
   `types/output/cursor.c:288 output_cursor_attempt_hardware()` skips hardware if
   `output->software_cursor_locks > 0`; `wlr_output_lock_software_cursors(output, true)`
   (`:59`) disables the hardware cursor and damages its old box.
   Hardware cursors bypass the compositor render pass entirely.
5. Software cursors are composited as the **last** step of the scene render pass:
   `subprojects/scenefx/types/scene/wlr_scene.c:3221`
   `wlr_output_add_software_cursors_to_render_pass(output, &render_pass->base, &render_data.damage)`,
   using wlroots' `types/output/cursor.c:90` which draws
   `wlr_render_pass_add_texture()` for each enabled/visible non-hardware cursor.
6. Frame/damage: `wlr_output->events.damage` is consumed by
   `scene_output_handle_damage()` (`wlr_scene.c:2382`) → `scene_output_damage()`
   (`:484`) → `wlr_output_schedule_frame()` + damage ring. Sway's `handle_frame()`
   (`sway/desktop/output.c:385`) → `output_repaint_timer_handler()` (`:341`) →
   `wlr_scene_output_needs_frame()` → `wlr_scene_output_build_state()` →
   `wlr_output_commit_state()`.

## 3. Integration points

### Sway (motion, config, damage, software-cursor lock)
- `include/sway/config.h` / `sway/config.c:359-424` — `struct cursor_motion_blur_config`
  inside `struct sway_config` with defaults and reload reset.
- `include/sway/input/cursor.h` — `struct cursor_motion_blur_state` field in
  `struct sway_cursor`.
- `sway/cursor_motion_blur.c` (new) + `include/sway/cursor_motion_blur.h` (new):
  - `cursor_motion_blur_on_motion(cursor, time_ns)` — velocity, direction, target,
    exponential smoothing; called from `pointer_motion()` right after
    `wlr_cursor_move()` (and touch/tablet motion paths).
  - `cursor_motion_blur_evaluate(cursor, now_ns)` — frame-rate-independent decay
    evaluation; called from `output_repaint_timer_handler()` before building state.
  - `cursor_motion_blur_damage_outputs(cursor, output)` — emits
    `wlr_output->events.damage` for the cursor box expanded by the blur extent,
    using the exact `wlr_output_cursor` box (hotspot/scale aware). Never full-screen.
  - `cursor_motion_blur_output_added/removed(output)` — manages Sway's
    `wlr_output_lock_software_cursors()` lock and restores hardware cursors on disable.
  - `cursor_motion_blur_sync_scene(cursor)` — pushes blur params to
    `root->root_scene` via `wlr_scene_set_cursor_motion_blur()`.
  - `cursor_motion_blur_reset(cursor)` — warps / config disable / cursor destroy.
- `sway/desktop/output.c` — hooks in `output_repaint_timer_handler()` and
  `handle_new_output()` / output destroy.
- `sway/commands/cursor_motion_blur.c` (new), registered in `sway/commands.c`
  (alphabetized `handlers[]`, `bsearch`), declared in `include/sway/commands.h`,
  listed in `sway/meson.build`:
  `cursor_motion_blur enable|disable`, `cursor_motion_blur_sensitivity <float>`,
  `cursor_motion_blur_max <float>`, `cursor_motion_blur_smoothing <float>`,
  `cursor_motion_blur_samples <int>`, `cursor_motion_blur_min_velocity <float>`.
  All commands take effect immediately (runtime `swaymsg` supported).
- Docs: `config.in`, `sway/sway.5.scd`, `README.md`, this file.

### scenefx (minimal GLSL effect on the existing software-cursor pass)
- New `render/fx_renderer/shaders/cursor_motion_blur.frag` + registration in
  `render/fx_renderer/shaders/meson.build`.
- `include/render/fx_renderer/shaders.h`, `render/fx_renderer/shaders.c`,
  `include/render/fx_renderer/fx_renderer.h`, `render/fx_renderer/fx_renderer.c` —
  link `cursor_motion_blur` shader program (same pattern as `tex_shader`).
- `include/scenefx/render/pass.h`, `render/fx_renderer/fx_pass.c` —
  `fx_render_pass_add_cursor_motion_blur()` renders one expanded cursor quad with
  weighted multi-sample directional blur in UV space (premultiplied alpha average,
  linear filtering, CLAMP_TO_EDGE, clipped to damage).
- `include/scenefx/types/fx/cursor_motion_blur_data.h` (new),
  `include/scenefx/types/wlr_scene.h`,
  `types/scene/wlr_scene.c` — `wlr_scene_set_cursor_motion_blur()` and
  `scene_output_add_software_cursors()` at line 3221, using public
  `output->cursors` to compute each software cursor's box/damage exactly as
  wlroots does, transforming the layout-space blur vector into output-buffer
  space (scale + `wlr_output_transform_invert(output->transform)`).

## 4. Validated defaults and math

Proposed `sensitivity 0.15` with `min_velocity 100` and `max 20` would saturate
at only 133 px/s (virtually every mouse move), giving a constant maximum blur.
Validated defaults:

| Option | Default | Range | Notes |
|---|---|---|---|
| `cursor_motion_blur` | `disable` | `enable`/`disable`/`toggle` | Off by default preserves normal behavior |
| `sensitivity` | `0.015` | `0..1` | blur px per px/s above threshold: 1000 px/s → 15 px |
| `max` | `20` | `0..64` | max blur length in layout px |
| `smoothing` | `0.08` | `0.005..1.0` | exponential time constant in seconds |
| `samples` | `12` | `2..32` | GLSL samples along the direction vector |
| `min_velocity` | `100` | `0..10000` | activation threshold in layout px/s |

- `velocity = (current - previous) / dt` (px/s, `CLOCK_MONOTONIC` nanoseconds),
  smoothed with a 12 ms exponential filter; `dt` clamped to >= 1 ms, a
  > 100 ms gap resets the previous position (no velocity spike after suspend),
  and a single-event jump > 400 px is treated as a teleport (reseed, no blur).
- `speed = hypot(vel_x, vel_y)`; `blur_target = clamp((speed - min_velocity) * sensitivity, 0, max)`.
- `alpha = 1 - expf(-dt / smoothing); blur_current += (blur_target - blur_current) * alpha`.
- Direction is smoothed as a **raw (un-normalized) vector** with
  `alpha_dir = 1 - expf(-dt / (smoothing * 0.5))` and is *never* re-normalized:
  normalize-after-update makes an exact U-turn a fixed point (the interpolated
  value `0.819*(+1) + 0.181*(-1)` renormalizes straight back to `+1`, so the
  direction could never flip). With the raw vector, a reversal passes through
  zero length, the streak collapses and rebuilds behind the new direction
  smoothly, and the vector length (<= 1) scales the effective blur. Zero-length
  direction is naturally safe (no streak) — no division by a near-zero length
  exists anywhere.
- Motion hold window of 25 ms; after that `blur_target = 0`, so blur decays to
  zero after the cursor stops and snaps to exactly 0 below 0.05 px (a final
  damaged frame clears the tail, then repaints stop).
- Decay steps compose analytically across outputs running at different refresh
  rates because `exp(-dt1/τ) * exp(-dt2/τ) = exp(-(dt1+dt2)/τ)`. Verified
  numerically: 60 Hz vs 165 Hz-subdivided decay produce identical values.

## 5. Shader design

The fragment shader samples `tex` at `v_texcoord + blur_uv * t` for
`t ∈ [0, 1]`, where `blur_uv` is the full blur displacement in UV space pointing
along the movement direction (so the streak trails *behind* the head). Weights
`1.0 - 0.7 * t` emphasize the sharp head and fade the tail; premultiplied RGBA
samples are averaged (no dark fringes, alpha preserved). UV samples are clamped
to the cursor's `src_box` to avoid bleeding from outside the cursor texture.
The destination quad is expanded by `|blur_vec|` on both axes so the tail is not
clipped, and rendering is clipped only to the current output damage region.
`GL_TEXTURE_2D` (RGBA/RGBX) cursor textures use the shader; external textures
fall back to `fx_render_pass_add_texture()`.

Since the window motion blur (section 8) shares this shader, each sample also
carries a rounded-corner mask (`corner_alpha` evaluated at the *head* position,
`gl_FragCoord + blur_offset * t`) so a window's rounded corners smear along the
direction of motion without bleeding outside the original rounded box, and the
whole streak is clipped by the window's `clipped_region` and
`discard_transparent` semantics exactly like `tex.frag`.

## 6. Performance and damage strategy

- No per-frame allocations, no CPU readback, no CPU-GPU sync; one extra GL draw
  call per visible software cursor only while blur > 0.
- Hardware cursors are disabled only while `cursor_motion_blur enable` is active;
  disabled restores Sway's lock (and refreshes the cursor image to re-arm hardware
  cursors).
- Damage is limited to the union of the cursor box and the blur extent
  (<= `max` px expansion), emitted via `wlr_output->events.damage`; full-screen
  damage is never forced.
- While blur decays, damaging that small region each frame schedules the next
  output frame; once blur reaches zero, one final damage clears the tail and
  redraws stop.

## 7. Implementation status

Complete and building (`ninja -C build`, all targets link; wlroots untouched).

### Sway (13 files)
- `sway/cursor_motion_blur.c` + `include/sway/cursor_motion_blur.h` (new) — motion
  tracking, decay, damage, software-cursor lock management, scene sync.
- `include/sway/input/cursor.h` — `struct cursor_motion_blur_state motion_blur` in
  `struct sway_cursor`.
- `sway/input/cursor.c` — hooks: `pointer_motion()`, `handle_tablet_tool_position()`,
  `sway_cursor_destroy()`, `cursor_warp_to_container()`, `cursor_warp_to_workspace()`,
  `warp_to_constraint_cursor_hint()`.
- `sway/commands/seat/cursor.c` — resets on programmatic `cursor move|set`.
- `sway/desktop/output.c` — `cursor_motion_blur_evaluate()` in
  `output_repaint_timer_handler()`; `cursor_motion_blur_output_added/removed()` in
  `handle_new_output()`/`begin_destroy()`.
- `include/sway/config.h`, `sway/config.c` — config struct + defaults (disable,
  0.015, 20, 0.08 s, 12, 100 px/s); `cursor_motion_blur_config_changed()` on reload.
- `include/sway/commands.h`, `sway/commands.c` (alphabetized `handlers[]`),
  `sway/commands/cursor_motion_blur.c` (new), `sway/meson.build` —
  `cursor_motion_blur enable|disable|toggle|sensitivity|max|smoothing|samples|min_velocity`
  plus `cursor_motion_blur_<param>` alias commands, all runtime-capable.
- Docs: `config.in`, `sway/sway.5.scd`, `README.md`, this file.

### scenefx (minimal renderer support; called out as required)
- `render/fx_renderer/shaders/cursor_motion_blur.frag` (new) — weighted
  multi-sample directional blur, premultiplied alpha, out-of-box samples
  transparent (no edge bleed).
- `render/fx_renderer/shaders/meson.build`, `render/fx_renderer/shaders.c`,
  `include/render/fx_renderer/shaders.h`, `include/render/fx_renderer/fx_renderer.h`,
  `render/fx_renderer/fx_renderer.c` — RGBA/RGBX program linking.
- `include/scenefx/render/pass.h`, `render/fx_renderer/fx_pass.c` —
  `fx_render_pass_add_cursor_motion_blur()` (expanded quad, UV-space blur,
  CLAMP_TO_EDGE, damage clip, external-texture fallback).
- `include/scenefx/types/fx/cursor_motion_blur_data.h` (new),
  `include/scenefx/types/wlr_scene.h`, `types/scene/wlr_scene.c` —
  `wlr_scene_set_cursor_motion_blur()` and `scene_output_add_software_cursors()`
  replacing `wlr_output_add_software_cursors_to_render_pass()` at the render
  call site (identical wlroots semantics when blur is off).

### Test results
- `ninja -C build`: clean, zero warnings for all touched files; `sway.5` scdoc
  man page regenerates.
- `sway --validate` config matrix: all valid forms accepted (subcommands,
  aliases, boundaries 0/1/2/32/0.005/10000); out-of-range and malformed values
  rejected per parameter with specific messages; bare `cursor_motion_blur` and
  unknown subcommands rejected.
- Numerical motion-math harness (mirror of `sway/cursor_motion_blur.c`):
  ramp saturates below max; stop holds 25 ms then decays to exactly zero
  (~640 ms) and never grows at rest; 60 Hz vs 165 Hz decay identical;
  U-turn direction flips smoothly through zero (caught and fixed a real
  fixed-point bug: normalize-after-update could never reverse a collinear
  direction); zero-length motion and teleports safe (no NaN/spike); warp reset
  reseeds without spikes; 20000 px/s flick saturates at max.
- Not verifiable in this environment (no display): on-hardware GLSL compile,
  visual streak, multi-seat cursors (blur currently follows the default seat's
  cursor — a second seat's software cursor on the same output shares the
  scene-level blur parameters).

## 8. Window motion blur

A second, fully independent effect applies the same directional blur to moving
**windows**. It reuses the math of section 4 (identical constants and
exponential filters) but samples positions differently: instead of motion
events, each container's `scene_tree` node is sampled once per output frame via
`wlr_scene_node_coords()` in `output_repaint_timer_handler()` right after the
cursor evaluate call. This makes it frame-rate independent by construction (dt
is real elapsed time) and it naturally covers every animation source: move,
resize, fullscreen zoom, floating drag, workspace slide/switch, and scrollable
columns.

Configuration is a separate `window_motion_blur` namespace (`enable`
(default off), `sensitivity 0.01`, `max 32`, `smoothing 0.06`, `samples 12`,
`min_velocity 200` — tuned for window-sized streaks and slightly noisier
per-frame sampling) with both subcommand and SwayFX-style alias forms, mirroring
the cursor commands.

Architecture:

- **Sway** (`sway/window_motion_blur.c`, new): per-container
  `struct window_motion_blur_state motion_blur` in `struct sway_container`.
  `window_motion_blur_evaluate()` walks the output's workspaces (tiling,
  floating, fullscreen; recursing into children) once per frame, updates
  velocity/blur/direction, syncs a `struct motion_blur_data` onto the
  container's scene tree, and damages the union of the previous and current
  boxes expanded by `(max_blur + 2) * output scale` in buffer coordinates.
  While the streak decays, that damage schedules the next frame; two final
  clear frames repaint the tail after the snap to zero.
- **scenefx**: `wlr_scene_tree_set_motion_blur()` stores the parameters on any
  `wlr_scene_tree`; render-list construction inherits them down the tree
  (cursor work established the direction/normalization rules, so a U-turn
  collapses the streak instead of flipping it).
  - Buffer nodes render through the generalized `fx_render_pass_add_motion_blur()`
    (same expanded-quad math as the cursor pass, plus rounded-corner and
    `clipped_region` uniforms). The clip region is the node's visibility region
    expanded along the streak and intersected with frame damage, so occlusion
    culling still applies and occluding windows (rendered later in the list)
    repaint over the tail.
  - Rect nodes (borders, title bars, dim rects) smear by layering shifted,
    fading copies along the streak — the alpha-weighted stack reproduces the
    shader's weighting, keeping title bars and borders visually attached to
    the streak.
  - Direct scanout is rejected for entries carrying an active blur so the
    effect is never silently dropped.
- Teleports are reseeded (single-frame jumps > 600 px — e.g. moving a window
  between outputs with animations disabled), and toggling the effect off
  resets state and damages the last streak region so nothing persists.

### Window blur test results
- `sway --validate`: all valid forms accepted; out-of-range/malformed values
  rejected per parameter; unknown subcommands rejected.
- Numerical harness (mirror of `sway/window_motion_blur.c`, per-frame
  sampling): ramp reaches the velocity target (integer node positions quantize
  per-frame velocity by ±1 px/frame — the 12 ms velocity filter absorbs it);
  decay settles in ~383 ms; 60 Hz vs 165 Hz trajectories identical (rel
  diff 0.0000); U-turn direction passes through zero (min |dir| 0.148) with
  exactly one sign flip; teleports and > 100 ms gaps reseed without spikes;
  slow motion below `min_velocity` produces no blur; zero motion is NaN-free.
