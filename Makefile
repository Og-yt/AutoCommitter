CC = gcc
CFLAGS += $(shell pkg-config --cflags gtk4)
LDLIBS += $(shell pkg-config --libs gtk4)

AutoCommitter.exe: main.c
	$(CC) $(CFLAGS) $< -o $@ $(LDLIBS)