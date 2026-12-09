CFLAGS ?= -Wall -Wextra

all: tmc5160-config

tmc5160-config: tmc5160-config.c
	$(CC) $(CPPFLAGS) $(CFLAGS) $< $(LDFLAGS) $(LDLIBS) -o $@

test.tmc5160-config: tmc5160-config

test.rotate-motor: tmc5160-config
	sh -n rotate-motor.sh
	sh -n pi-rotate-motors.sh

test.stallguard-velocity: tmc5160-config
	sh -n stallguard-velocity.sh

clean:
	rm -f tmc5160-config
	rm -rf tmp

.PHONY: all clean test.tmc5160-config test.rotate-motor test.stallguard-velocity
