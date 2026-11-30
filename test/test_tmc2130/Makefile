CFLAGS ?= -Wall -Wextra

all: tmc2130-config

tmc2130-config: tmc2130-config.c
	$(CC) $(CPPFLAGS) $(CFLAGS) $< $(LDFLAGS) $(LDLIBS) -o $@

test.tmc2130-config: tmc2130-config

test.rotate-motor: tmc2130-config
	sh -n rotate-motor.sh
	sh -n pi-rotate-motors.sh

test.stallguard-velocity: tmc2130-config
	sh -n stallguard-velocity.sh

clean:
	rm -f tmc2130-config
	rm -rf tmp

.PHONY: all clean test.tmc2130-config test.rotate-motor test.stallguard-velocity
