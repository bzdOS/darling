/*
 * A diagnostic or opt-in switch taken from the environment.
 *
 * Off: not set, empty, "0..." (anything starting with a zero), "no", "off" or "false" in any case. Anything else is
 * on. Launchers pass NAME=0 to mean off, so testing only that the variable is set turns the switch on.
 *
 * No includes and no declarations: loader, server, guest libraries and probes built without libc headers include
 * it, and each brings its own getenv.
 */
#ifndef DARLING_ENV_SWITCH_H
#define DARLING_ENV_SWITCH_H

/* START_ENV_SWITCH_VALUE */
/* word is lower case letters */
static inline int darling_env_word_is(const char* value, const char* word) {
	while (*word != '\0' && (*value | 0x20) == *word) {
		value++;
		word++;
	}
	return *word == '\0' && *value == '\0';
}

static inline int darling_env_value_on(const char* value) {
	return value != 0 && value[0] != '\0' && value[0] != '0' && !darling_env_word_is(value, "no") &&
		!darling_env_word_is(value, "off") && !darling_env_word_is(value, "false");
}

/* for a switch that is on unless turned off */
static inline int darling_env_value_on_by_default(const char* value) {
	return value == 0 || value[0] == '\0' || darling_env_value_on(value);
}
/* END_ENV_SWITCH_VALUE */

#define darling_env_switch(name) darling_env_value_on(getenv(name))

/* For a switch asked on a hot path: defines `int function(void)`, which reads the environment once. */
#define DARLING_ENV_SWITCH_CACHED(function, name) \
	static int function(void) { \
		static int on = -1; \
		if (on < 0) \
			on = darling_env_switch(name); \
		return on; \
	}

#endif
