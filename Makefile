CC      = gcc
CFLAGS  = -Wall -Wextra -O2 -std=c11 -Isrc -MMD -MP -pthread
LDLIBS  = -pthread
BUILD   = build

COMMON  = proto net garbler stats
SENDER_OBJS   = $(addprefix $(BUILD)/,sender.o reader.o $(COMMON:=.o))
RECEIVER_OBJS = $(addprefix $(BUILD)/,receiver.o writer.o $(COMMON:=.o))

all: sender receiver

sender: $(SENDER_OBJS)
	$(CC) $^ $(LDLIBS) -o $@

receiver: $(RECEIVER_OBJS)
	$(CC) $^ $(LDLIBS) -o $@

$(BUILD)/%.o: src/%.c | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD):
	mkdir -p $(BUILD)

test: all
	scripts/edge_tests.sh

clean:
	rm -rf $(BUILD) sender receiver

-include $(wildcard $(BUILD)/*.d)

.PHONY: all clean test
