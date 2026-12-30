#ifndef _SWAY_WINDOW_MOTION_BLUR_H
#define _SWAY_WINDOW_MOTION_BLUR_H

#include <stdbool.h>
#include <stdint.h>

struct sway_container;
struct sway_output;

struct window_motion_blur_state {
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
	// Damage frames still needed to clear the final tail after stopping.
	int clear_frames;
};

void window_motion_blur_evaluate(struct sway_output *output, uint64_t now_ns);
void window_motion_blur_config_changed(void);

#endif
