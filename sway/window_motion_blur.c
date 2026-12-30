#include <math.h>
#include <wlr/types/wlr_output.h>
#include <wlr/util/box.h>
#include <wlr/util/transform.h>
#include "config.h"
#include "sway/cursor_motion_blur.h"
#include "sway/output.h"
#include "sway/tree/container.h"
#include "sway/tree/root.h"
#include "sway/tree/workspace.h"
#include "sway/window_motion_blur.h"

#define NS_PER_SEC 1000000000.0
#define MOTION_HOLD_NS (25ULL * 1000000ULL)
#define MAX_MOTION_GAP_NS (100ULL * 1000000ULL)
#define MIN_MOTION_DT_NS (1000000ULL)
#define VELOCITY_SMOOTHING_S 0.012f
#define BLUR_SNAP_EPS 0.05f
#define MAX_VELOCITY 20000.0
// Single-frame jumps larger than this are workspace/container teleports rather
// than animated movement: reseed instead of smearing across the whole screen.
#define TELEPORT_EPS_PX 600.0

static void reset_state(struct window_motion_blur_state *state) {
	state->velocity_x = state->velocity_y = 0.0;
	state->direction_x = state->direction_y = 0.0;
	state->blur_current = state->blur_target = 0.0f;
	state->active = false;
	state->has_position = false;
}

static void sync_tree(struct sway_container *con) {
	const struct window_motion_blur_state *state = &con->motion_blur;
	struct motion_blur_data data = {0};
	if (config && config->window_motion_blur.enable &&
			state->active && state->blur_current > 0.0f) {
		data.enabled = true;
		data.direction_x = (float)state->direction_x;
		data.direction_y = (float)state->direction_y;
		data.strength = state->blur_current;
		data.samples = config->window_motion_blur.samples;
	}
	wlr_scene_tree_set_motion_blur(con->scene_tree,
		data.enabled ? &data : NULL);
}

/**
 * Damage the union of the window's previous and current boxes (expanded by the
 * maximum blur) in output buffer coordinates. Only the moving window's region
 * is repainted, never the whole screen.
 */
static void damage_output(struct sway_container *con, struct sway_output *output) {
	struct wlr_output *wlr_output = output->wlr_output;
	if (!wlr_output || !wlr_output->enabled || !output->scene_output || !config) {
		return;
	}

	const struct window_motion_blur_state *state = &con->motion_blur;
	int width = con->current.width;
	int height = con->current.height;
	if (con->animation_state.current_width > 0) {
		width = con->animation_state.current_width;
	}
	if (con->animation_state.current_height > 0) {
		height = con->animation_state.current_height;
	}
	if (width <= 0 || height <= 0) {
		return;
	}

	int margin = (int)ceilf((config->window_motion_blur.max_blur + 2.0f) *
		wlr_output->scale);
	int x1 = (int)fmin(state->prev_x, state->x) - output->lx - margin;
	int y1 = (int)fmin(state->prev_y, state->y) - output->ly - margin;
	int x2 = (int)fmax(state->prev_x, state->x) + width - output->lx + margin;
	int y2 = (int)fmax(state->prev_y, state->y) + height - output->ly + margin;

	struct wlr_box box = {
		.x = (int)round(x1 * wlr_output->scale),
		.y = (int)round(y1 * wlr_output->scale),
	};
	box.width = (int)round(x2 * wlr_output->scale) - box.x;
	box.height = (int)round(y2 * wlr_output->scale) - box.y;

	int trans_width, trans_height;
	wlr_output_transformed_resolution(wlr_output, &trans_width, &trans_height);
	wlr_box_transform(&box, &box,
		wlr_output_transform_invert(wlr_output->transform),
		trans_width, trans_height);

	if (box.width <= 0 || box.height <= 0) {
		return;
	}
	pixman_region32_t damage;
	pixman_region32_init_rect(&damage, box.x, box.y, box.width, box.height);
	wlr_scene_output_damage(output->scene_output, &damage);
	pixman_region32_fini(&damage);
}

static void window_motion_blur_configure_container(struct sway_container *con,
		struct sway_output *output, uint64_t now_ns) {
	if (!con || !con->scene_tree || !output) {
		return;
	}
	if (!config || !config->window_motion_blur.enable) {
		sync_tree(con);
		return;
	}

	struct window_motion_blur_state *state = &con->motion_blur;
	int gx, gy;
	wlr_scene_node_coords(&con->scene_tree->node, &gx, &gy);

	bool was_active = state->active;
	if (now_ns > state->last_update_ns) {
		uint64_t dt_ns = now_ns - state->last_update_ns;
		state->last_update_ns = now_ns;

		if (state->active &&
				now_ns - state->last_motion_ns > MOTION_HOLD_NS) {
			// Decay toward zero when no motion is arriving. Steps compose
			// analytically across outputs with different refresh rates.
			float smoothing = config->window_motion_blur.smoothing > 0.0f ?
				config->window_motion_blur.smoothing : 0.06f;
			float alpha = 1.0f - expf(-((float)dt_ns / (float)NS_PER_SEC) / smoothing);
			state->blur_current += (0.0f - state->blur_current) * alpha;
			if (state->blur_current < BLUR_SNAP_EPS) {
				reset_state(state);
				state->last_update_ns = now_ns;
			}
		}

		if (!state->has_position) {
			state->x = state->prev_x = gx;
			state->y = state->prev_y = gy;
			state->last_motion_ns = now_ns;
			state->has_position = true;
		} else if (gx != (int)state->x || gy != (int)state->y) {
			uint64_t motion_dt_ns = now_ns - state->last_motion_ns;
			float dt_s = (float)(motion_dt_ns < MIN_MOTION_DT_NS ?
				MIN_MOTION_DT_NS : motion_dt_ns) / (float)NS_PER_SEC;
			double dx = gx - state->x;
			double dy = gy - state->y;

			if (motion_dt_ns > MAX_MOTION_GAP_NS ||
					fabs(dx) > TELEPORT_EPS_PX || fabs(dy) > TELEPORT_EPS_PX) {
				// Teleport (workspace switch with animations disabled,
				// output move): reseed without a velocity spike.
				state->prev_x = state->x;
				state->prev_y = state->y;
				state->x = gx;
				state->y = gy;
				state->velocity_x = state->velocity_y = 0.0;
				state->blur_target = 0.0f;
				state->last_motion_ns = now_ns;
			} else {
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

				float min_velocity = config->window_motion_blur.min_velocity;
				float sensitivity = config->window_motion_blur.sensitivity;
				float target = speed > min_velocity ?
					(speed - min_velocity) * sensitivity : 0.0f;
				if (target > config->window_motion_blur.max_blur) {
					target = config->window_motion_blur.max_blur;
				}
				state->blur_target = target;

				float smoothing = config->window_motion_blur.smoothing > 0.0f ?
					config->window_motion_blur.smoothing : 0.06f;
				float alpha = 1.0f - expf(-dt_s / smoothing);
				state->blur_current += (target - state->blur_current) * alpha;

				if (speed > 1.0) {
					// Raw (un-normalized) direction vector: a U-turn passes
					// through zero length so the streak collapses and
					// rebuilds behind the new direction.
					double tx = state->velocity_x / speed;
					double ty = state->velocity_y / speed;
					float dir_alpha = 1.0f - expf(-dt_s / (smoothing * 0.5f));
					state->direction_x += (tx - state->direction_x) * dir_alpha;
					state->direction_y += (ty - state->direction_y) * dir_alpha;
				}

				state->prev_x = state->x;
				state->prev_y = state->y;
				state->x = gx;
				state->y = gy;
				state->last_motion_ns = now_ns;
				state->active = state->blur_current >= BLUR_SNAP_EPS ||
					target >= BLUR_SNAP_EPS;
			}
		}
	}

	if (was_active && !state->active) {
		state->clear_frames = 2;
	}
	sync_tree(con);
	if (state->active || state->clear_frames > 0) {
		damage_output(con, output);
		if (!state->active && state->clear_frames > 0) {
			state->clear_frames--;
		}
	}
}

typedef void (*container_visit_func_t)(struct sway_container *con,
	struct sway_output *output, uint64_t now_ns);

static void visit_container_tree(struct sway_container *con,
		struct sway_output *output, uint64_t now_ns,
		container_visit_func_t visit) {
	visit(con, output, now_ns);
	list_t *children = node_get_children(&con->node);
	if (children) {
		for (int i = 0; i < children->length; i++) {
			visit_container_tree(children->items[i], output, now_ns, visit);
		}
	}
}

static void visit_output_containers(struct sway_output *output, uint64_t now_ns,
		container_visit_func_t visit) {
	if (!output || !output->workspaces) {
		return;
	}
	for (int i = 0; i < output->workspaces->length; i++) {
		struct sway_workspace *ws = output->workspaces->items[i];
		// Fullscreen containers remain in the tiling list, so they are
		// covered by the tiling walk.
		for (int j = 0; j < ws->tiling->length; j++) {
			visit_container_tree(ws->tiling->items[j], output, now_ns, visit);
		}
		for (int j = 0; j < ws->floating->length; j++) {
			visit_container_tree(ws->floating->items[j], output, now_ns, visit);
		}
	}
}

void window_motion_blur_evaluate(struct sway_output *output, uint64_t now_ns) {
	if (!config || !config->window_motion_blur.enable) {
		return;
	}
	visit_output_containers(output, now_ns, window_motion_blur_configure_container);
}

static void clear_container(struct sway_container *con,
		struct sway_output *output, uint64_t now_ns) {
	reset_state(&con->motion_blur);
	sync_tree(con);
	damage_output(con, output);
}

void window_motion_blur_config_changed(void) {
	if (!root) {
		return;
	}
	bool enable = config && config->window_motion_blur.enable;

	struct sway_output *output;
	wl_list_for_each(output, &root->all_outputs, link) {
		if (enable) {
			// Reseed positions so toggling the effect on never creates a spike.
			visit_output_containers(output, 0, window_motion_blur_configure_container);
		} else {
			visit_output_containers(output, 0, clear_container);
		}
	}
}
