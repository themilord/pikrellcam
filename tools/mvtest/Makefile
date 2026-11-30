# mvtest, jpegtest: built on the Pi (or in the rpios image, tools/rpios) with plain make.
CFLAGS ?= -O2 -Wall -Wextra
CPPFLAGS += -I../../kernel/include
PKC = ../../src

all: mvtest jpegtest

mvtest: mvtest.c ../../kernel/include/bcm2835-codec-mv.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ mvtest.c

# the hardware JPEG encoder of pikrellcam itself, libjpeg to decode and compare
JPEG_SRC = $(PKC)/jpeg_v4l2.c $(PKC)/jpeg_pack.c $(PKC)/jpeg_enc.c
jpegtest: jpegtest.c $(JPEG_SRC) $(PKC)/jpeg_v4l2.h $(PKC)/jpeg_enc.h
	$(CC) $(CPPFLAGS) -I$(PKC) $(CFLAGS) -o $@ jpegtest.c $(JPEG_SRC) -ljpeg

clean:
	rm -f mvtest jpegtest
