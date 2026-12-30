#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "sway/commands.h"
#include "sway/config.h"
#include "sway/window_motion_blur.h"

static struct cmd_results *parse_float_arg(int argc, char **argv,
		const char *name, float min, float max, float *out) {
	struct cmd_results *error = checkarg(argc, name, EXPECTED_EQUAL_TO, 1);
	if (error) {
		return error;
	}

	char *end;
	errno = 0;
	float value = strtof(argv[0], &end);
	if (errno != 0 || *end != '\0' || !isfinite(value) ||
			value < min || value > max) {
		return cmd_results_new(CMD_FAILURE,
			"Invalid %s value '%s' (expected %g - %g)",
			name, argv[0], min, max);
	}
	*out = value;
	return NULL;
}

static struct cmd_results *apply_float(int argc, char **argv,
		const char *name, float min, float max, float *field) {
	float value;
	struct cmd_results *error =
		parse_float_arg(argc, argv, name, min, max, &value);
	if (error) {
		return error;
	}
	*field = value;
	window_motion_blur_config_changed();
	return cmd_results_new(CMD_SUCCESS, NULL);
}

static struct cmd_results *set_enable(bool enable) {
	config->window_motion_blur.enable = enable;
	window_motion_blur_config_changed();
	return cmd_results_new(CMD_SUCCESS, NULL);
}

struct cmd_results *cmd_window_motion_blur(int argc, char **argv) {
	struct cmd_results *error = NULL;
	if ((error = checkarg(argc, "window_motion_blur", EXPECTED_AT_LEAST, 1))) {
		return error;
	}

	if (strcasecmp(argv[0], "enable") == 0) {
		return set_enable(true);
	} else if (strcasecmp(argv[0], "disable") == 0) {
		return set_enable(false);
	} else if (strcasecmp(argv[0], "toggle") == 0) {
		return set_enable(!config->window_motion_blur.enable);
	} else if (strcasecmp(argv[0], "sensitivity") == 0) {
		return apply_float(argc - 1, argv + 1, "window_motion_blur sensitivity",
			0.0f, 1.0f, &config->window_motion_blur.sensitivity);
	} else if (strcasecmp(argv[0], "max") == 0) {
		return apply_float(argc - 1, argv + 1, "window_motion_blur max",
			0.0f, 64.0f, &config->window_motion_blur.max_blur);
	} else if (strcasecmp(argv[0], "smoothing") == 0) {
		return apply_float(argc - 1, argv + 1, "window_motion_blur smoothing",
			0.005f, 1.0f, &config->window_motion_blur.smoothing);
	} else if (strcasecmp(argv[0], "min_velocity") == 0) {
		return apply_float(argc - 1, argv + 1,
			"window_motion_blur min_velocity", 0.0f, 10000.0f,
			&config->window_motion_blur.min_velocity);
	} else if (strcasecmp(argv[0], "samples") == 0) {
		return cmd_window_motion_blur_samples(argc - 1, argv + 1);
	}

	return cmd_results_new(CMD_FAILURE,
		"Expected 'window_motion_blur enable|disable|toggle', "
		"'window_motion_blur sensitivity <float>', "
		"'window_motion_blur max <float>', "
		"'window_motion_blur smoothing <float>', "
		"'window_motion_blur samples <int>', or "
		"'window_motion_blur min_velocity <float>'");
}

struct cmd_results *cmd_window_motion_blur_sensitivity(int argc, char **argv) {
	return apply_float(argc, argv, "window_motion_blur_sensitivity",
		0.0f, 1.0f, &config->window_motion_blur.sensitivity);
}

struct cmd_results *cmd_window_motion_blur_max(int argc, char **argv) {
	return apply_float(argc, argv, "window_motion_blur_max",
		0.0f, 64.0f, &config->window_motion_blur.max_blur);
}

struct cmd_results *cmd_window_motion_blur_smoothing(int argc, char **argv) {
	return apply_float(argc, argv, "window_motion_blur_smoothing",
		0.005f, 1.0f, &config->window_motion_blur.smoothing);
}

struct cmd_results *cmd_window_motion_blur_min_velocity(int argc, char **argv) {
	return apply_float(argc, argv, "window_motion_blur_min_velocity",
		0.0f, 10000.0f, &config->window_motion_blur.min_velocity);
}

struct cmd_results *cmd_window_motion_blur_samples(int argc, char **argv) {
	struct cmd_results *error = NULL;
	if ((error = checkarg(argc, "window_motion_blur_samples",
			EXPECTED_EQUAL_TO, 1))) {
		return error;
	}

	char *end;
	errno = 0;
	long value = strtol(argv[0], &end, 10);
	if (errno != 0 || *end != '\0' || value < 2 || value > 32) {
		return cmd_results_new(CMD_FAILURE,
			"Invalid window_motion_blur_samples value '%s' (expected 2 - 32)",
			argv[0]);
	}
	config->window_motion_blur.samples = (int)value;
	window_motion_blur_config_changed();
	return cmd_results_new(CMD_SUCCESS, NULL);
}
