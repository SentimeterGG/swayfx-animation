#ifndef _SWAY_CURSOR_MOTION_BLUR_H
#define _SWAY_CURSOR_MOTION_BLUR_H

#include <stdbool.h>
#include <stdint.h>

struct sway_cursor;
struct sway_output;

struct cursor_motion_blur_state {
	double prev_x, prev_y;
	double x, y;
	uint64_t last_motion_ns;
	uint64_t last_update_ns;
	double velocity_x, velocity_y;
	double direction_x, direction_y;
	float blur_current;
	float blur_target;
	bool has_position;
	bool active;
};

uint64_t cursor_motion_blur_now_ns(void);

void cursor_motion_blur_on_motion(struct sway_cursor *cursor, uint64_t now_ns);
void cursor_motion_blur_evaluate(struct sway_cursor *cursor,
	struct sway_output *output, uint64_t now_ns);
void cursor_motion_blur_damage_outputs(struct sway_cursor *cursor);
void cursor_motion_blur_damage_output(struct sway_cursor *cursor,
	struct sway_output *output);
void cursor_motion_blur_sync_scene(struct sway_cursor *cursor);
void cursor_motion_blur_config_changed(void);
void cursor_motion_blur_output_added(struct sway_output *output);
void cursor_motion_blur_output_removed(struct sway_output *output);
void cursor_motion_blur_reset(struct sway_cursor *cursor);

#endif
