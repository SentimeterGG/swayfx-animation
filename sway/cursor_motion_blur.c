#include <math.h>
#include <time.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_output_layout.h>
#include "config.h"
#include "sway/cursor_motion_blur.h"
#include "sway/input/cursor.h"
#include "sway/input/input-manager.h"
#include "sway/input/seat.h"
#include "sway/output.h"
#include "sway/tree/root.h"

#define NS_PER_SEC 1000000000.0
#define MOTION_HOLD_NS (25ULL * 1000000ULL)
#define MAX_MOTION_GAP_NS (100ULL * 1000000ULL)
#define MIN_MOTION_DT_NS (1000000ULL)
#define VELOCITY_SMOOTHING_S 0.012f
#define BLUR_SNAP_EPS 0.05f
#define MAX_VELOCITY 20000.0
// Single-event jumps larger than this are teleports (constraint warps,
// absolute tool jumps), not motion: reseed instead of blurring.
#define TELEPORT_EPS_PX 400.0

static struct sway_cursor *default_cursor(void) {
	struct sway_seat *seat = input_manager_get_seat("seat0", false);
	return seat ? seat->cursor : NULL;
}

uint64_t cursor_motion_blur_now_ns(void) {
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint64_t)now.tv_sec * 1000000000ULL + (uint64_t)now.tv_nsec;
}

static void reset_state(struct cursor_motion_blur_state *state) {
	state->velocity_x = state->velocity_y = 0.0;
	state->direction_x = state->direction_y = 0.0;
	state->blur_current = state->blur_target = 0.0f;
	state->active = false;
	// Force the next motion event to reseed prev_x/prev_y from the current
	// position so warps never produce a velocity spike.
	state->has_position = false;
}

static void apply_lock(struct sway_output *output, bool lock) {
	if (output->cursor_motion_blur_lock == lock) {
		return;
	}
	output->cursor_motion_blur_lock = lock;
	wlr_output_lock_software_cursors(output->wlr_output, lock);
}

void cursor_motion_blur_output_added(struct sway_output *output) {
	if (config && config->cursor_motion_blur.enable) {
		apply_lock(output, true);
	}
}

void cursor_motion_blur_output_removed(struct sway_output *output) {
	if (output->cursor_motion_blur_lock) {
		output->cursor_motion_blur_lock = false;
		wlr_output_lock_software_cursors(output->wlr_output, false);
	}
}

void cursor_motion_blur_reset(struct sway_cursor *cursor) {
	if (!cursor) {
		return;
	}
	reset_state(&cursor->motion_blur);
	cursor->motion_blur.last_motion_ns = cursor_motion_blur_now_ns();
	cursor->motion_blur.last_update_ns = cursor->motion_blur.last_motion_ns;
	cursor_motion_blur_sync_scene(cursor);
	cursor_motion_blur_damage_outputs(cursor);
}

void cursor_motion_blur_sync_scene(struct sway_cursor *cursor) {
	if (!root || !root->root_scene) {
		return;
	}
	if (!cursor) {
		cursor = default_cursor();
	}

	struct cursor_motion_blur_data data = {0};
	if (cursor && config && config->cursor_motion_blur.enable &&
			cursor->motion_blur.active && cursor->motion_blur.blur_current > 0.0f) {
		const struct cursor_motion_blur_state *state = &cursor->motion_blur;
		data.enabled = true;
		data.direction_x = (float)state->direction_x;
		data.direction_y = (float)state->direction_y;
		data.strength = state->blur_current;
		data.samples = config->cursor_motion_blur.samples;
	}
	wlr_scene_set_cursor_motion_blur(root->root_scene, &data);
}

/**
 * Advance decay when no motion is arriving. During continuous motion the motion
 * handler owns the smoothing step, so this only updates the timestamp.
 * Returns true when blur_current changed and the output needs a repaint.
 */
static bool advance_decay(struct cursor_motion_blur_state *state, uint64_t now_ns) {
	if (now_ns <= state->last_update_ns) {
		return false;
	}
	uint64_t dt_ns = now_ns - state->last_update_ns;
	state->last_update_ns = now_ns;

	if (!state->active) {
		return false;
	}
	if (now_ns - state->last_motion_ns <= MOTION_HOLD_NS) {
		return false;
	}

	float smoothing = config && config->cursor_motion_blur.smoothing > 0.0f ?
		config->cursor_motion_blur.smoothing : 0.08f;
	float alpha = 1.0f - expf(-((float)dt_ns / (float)NS_PER_SEC) / smoothing);
	state->blur_current += (0.0f - state->blur_current) * alpha;
	if (state->blur_current < BLUR_SNAP_EPS) {
		reset_state(state);
	}
	return true;
}

void cursor_motion_blur_on_motion(struct sway_cursor *cursor, uint64_t now_ns) {
	if (!cursor || !config || !config->cursor_motion_blur.enable) {
		return;
	}

	struct cursor_motion_blur_state *state = &cursor->motion_blur;
	struct wlr_cursor *wlr_cursor = cursor->cursor;
	double x = wlr_cursor->x;
	double y = wlr_cursor->y;
	bool was_active = state->active;

	if (!state->has_position) {
		state->x = state->prev_x = x;
		state->y = state->prev_y = y;
		state->last_motion_ns = state->last_update_ns = now_ns;
		state->has_position = true;
		return;
	}

	advance_decay(state, now_ns);

	uint64_t dt_ns = now_ns - state->last_motion_ns;
	state->x = x;
	state->y = y;

	if (dt_ns < MIN_MOTION_DT_NS) {
		dt_ns = MIN_MOTION_DT_NS;
	}
	float dt_s = (float)dt_ns / (float)NS_PER_SEC;

	if (dt_ns > MAX_MOTION_GAP_NS) {
		// Long pause or resume after suspend: avoid a bogus velocity spike.
		state->prev_x = x;
		state->prev_y = y;
		state->velocity_x = state->velocity_y = 0.0;
		state->blur_target = 0.0f;
		state->last_motion_ns = state->last_update_ns = now_ns;
		return;
	}

	if (fabs(x - state->prev_x) > TELEPORT_EPS_PX ||
			fabs(y - state->prev_y) > TELEPORT_EPS_PX) {
		// Teleport (constraint warp, absolute tool jump): reseed instead of
		// blurring; the existing streak keeps decaying naturally.
		state->prev_x = x;
		state->prev_y = y;
		state->velocity_x = state->velocity_y = 0.0;
		state->blur_target = 0.0f;
		state->last_motion_ns = state->last_update_ns = now_ns;
		return;
	}

	double dx = x - state->prev_x;
	double dy = y - state->prev_y;
	double inst_vx = dx / dt_s;
	double inst_vy = dy / dt_s;
	double inst_speed = hypot(inst_vx, inst_vy);
	if (inst_speed > MAX_VELOCITY) {
		double scale = MAX_VELOCITY / inst_speed;
		inst_vx *= scale;
		inst_vy *= scale;
		inst_speed = MAX_VELOCITY;
	}

	float v_alpha = 1.0f - expf(-dt_s / VELOCITY_SMOOTHING_S);
	state->velocity_x += (inst_vx - state->velocity_x) * v_alpha;
	state->velocity_y += (inst_vy - state->velocity_y) * v_alpha;

	double speed = hypot(state->velocity_x, state->velocity_y);
	float min_velocity = config->cursor_motion_blur.min_velocity;
	float sensitivity = config->cursor_motion_blur.sensitivity;
	float max_blur = config->cursor_motion_blur.max_blur;

	float target = (speed > min_velocity) ?
		(speed - min_velocity) * sensitivity : 0.0f;
	if (target > max_blur) {
		target = max_blur;
	}
	state->blur_target = target;

	float smoothing = config->cursor_motion_blur.smoothing > 0.0f ?
		config->cursor_motion_blur.smoothing : 0.08f;
	float alpha = 1.0f - expf(-dt_s / smoothing);
	state->blur_current += (target - state->blur_current) * alpha;

	if (speed > 1.0) {
		// Smooth the raw direction vector WITHOUT renormalizing: an exact
		// U-turn (collinear reversal) is a fixed point under
		// normalize-after-update and could never flip. Instead the vector
		// passes through zero length, so the streak collapses and rebuilds
		// behind the new direction smoothly. The length (<= 1) scales the
		// effective blur, and zero length is naturally safe (no streak).
		double tx = state->velocity_x / speed;
		double ty = state->velocity_y / speed;
		float dir_alpha = 1.0f - expf(-dt_s / (smoothing * 0.5f));
		state->direction_x += (tx - state->direction_x) * dir_alpha;
		state->direction_y += (ty - state->direction_y) * dir_alpha;
	}

	state->prev_x = x;
	state->prev_y = y;
	state->last_motion_ns = state->last_update_ns = now_ns;

	if (state->blur_current < BLUR_SNAP_EPS && target == 0.0f) {
		// Streak fully settled during slow motion: stop drawing it, but keep
		// velocity tracking so the next fast motion reacts immediately.
		state->blur_current = state->blur_target = 0.0f;
		state->active = false;
	} else {
		state->active = true;
	}

	if (was_active || state->active) {
		cursor_motion_blur_sync_scene(cursor);
		cursor_motion_blur_damage_outputs(cursor);
	}
}

void cursor_motion_blur_evaluate(struct sway_cursor *cursor,
		struct sway_output *output, uint64_t now_ns) {
	if (!config || !config->cursor_motion_blur.enable || !cursor || !output) {
		return;
	}
	if (advance_decay(&cursor->motion_blur, now_ns)) {
		cursor_motion_blur_sync_scene(cursor);
		cursor_motion_blur_damage_output(NULL, output);
	}
}

void cursor_motion_blur_damage_output(struct sway_cursor *cursor,
		struct sway_output *output) {
	if (!root || !config) {
		return;
	}
	if (cursor) {
		cursor_motion_blur_sync_scene(cursor);
	}

	struct sway_output *out;
	wl_list_for_each(out, &root->all_outputs, link) {
		if (output && out != output) {
			continue;
		}
		struct wlr_output *wlr_output = out->wlr_output;
		if (!wlr_output || !wlr_output->enabled) {
			continue;
		}
		int out_margin = (int)ceilf((config->cursor_motion_blur.max_blur + 2.0f) *
			wlr_output->scale);

		struct wlr_output_cursor *oc;
		wl_list_for_each(oc, &wlr_output->cursors, link) {
			if (!oc->enabled || !oc->visible) {
				continue;
			}
			pixman_region32_t damage;
			pixman_region32_init_rect(&damage,
				oc->x - oc->hotspot_x - out_margin,
				oc->y - oc->hotspot_y - out_margin,
				oc->width + 2 * out_margin,
				oc->height + 2 * out_margin);

			struct wlr_output_event_damage event = {
				.output = wlr_output,
				.damage = &damage,
			};
			wl_signal_emit_mutable(&wlr_output->events.damage, &event);
			pixman_region32_fini(&damage);
		}
	}
}

void cursor_motion_blur_damage_outputs(struct sway_cursor *cursor) {
	cursor_motion_blur_damage_output(cursor, NULL);
}

void cursor_motion_blur_config_changed(void) {
	if (!root) {
		return;
	}
	bool enable = config && config->cursor_motion_blur.enable;

	struct sway_output *output;
	wl_list_for_each(output, &root->all_outputs, link) {
		apply_lock(output, enable);
	}

	struct sway_cursor *cursor = default_cursor();
	if (!enable && cursor) {
		reset_state(&cursor->motion_blur);
		// wlroots does not immediately retry hardware cursors when the last
		// software cursor lock is released; refresh the image to re-arm them.
		// Skip while hidden: cursor_unhide() re-applies the image later.
		if (!cursor->hidden) {
			wlr_cursor_unset_image(cursor->cursor);
			if (cursor->image_surface) {
				wlr_cursor_set_surface(cursor->cursor, cursor->image_surface,
					cursor->hotspot_x, cursor->hotspot_y);
			} else if (cursor->image) {
				wlr_cursor_set_xcursor(cursor->cursor, cursor->xcursor_manager,
					cursor->image);
			}
		}
	}
	cursor_motion_blur_sync_scene(cursor);
	cursor_motion_blur_damage_outputs(cursor);
}
