CC      = gcc
CFLAGS  = -Wall -Wextra -O2 -std=c11
LDLIBS  =

all: sender receiver

sender:   sender.o   proto.o net.o garbler.o stats.o
receiver: receiver.o proto.o net.o garbler.o stats.o

%.o: %.c %.h
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f sender receiver *.o

.PHONY: all clean
