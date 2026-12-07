CC = gcc
CFLAGS = -O2

all: init initrd

init: init.c
	$(CC) $(CFLAGS) -o $@ $<

initrd: init
	./mk_initrd

clean:
	rm -f *~ init initrd
	rm -rf initrd-tmp.*
