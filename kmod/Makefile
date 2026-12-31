obj-m := swdma.o
K ?= /lib/modules/$(shell uname -r)/build
all:
	$(MAKE) -C $(K) M=$(CURDIR) modules
