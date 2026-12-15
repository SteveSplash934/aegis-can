CC = qcc -Vgcc_ntox86_64
CFLAGS = -O2 -Wall -Wextra

PROGRAMS = vcan_resmgr aeb_controller sensor_sim
TARGETS = $(addprefix output/,$(PROGRAMS))

all: $(TARGETS)

output:
	mkdir -p output

output/%: %.c aegis_proto.h | output
	$(CC) $(CFLAGS) $< -o $@

clean:
	rm -f $(TARGETS)

.PHONY: all clean
