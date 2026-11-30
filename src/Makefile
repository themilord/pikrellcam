
EXECUTABLE = ../pikrellcam
LIBKRELLM_ROOT := ../libkrellm
BUILDDIR ?= /tmp/build-pikrellcam

MODULES   := glcd utils

LIBKRELLM_DIRS=$(addprefix $(LIBKRELLM_ROOT)/,$(MODULES))
#$(info $(LIBKRELLM_DIRS))

INCLUDES  := $(addprefix -I,$(LIBKRELLM_DIRS))
#$(info $(INCLUDES))

# Raspberry Pi OS trixie: libcamera (camera), V4L2 (H.264 encoder, the patched
# bcm2835-codec's motion vector control: ../kernel/include), JPEG encoder
# (V4L2, /dev/video31), libjpeg-turbo when there is none.
# apt install libcamera-dev libjpeg62-turbo-dev libasound2-dev libmp3lame-dev
LIBCAMERA_CFLAGS ?= $(shell pkg-config --cflags libcamera)
LIBCAMERA_LIBS ?= $(shell pkg-config --libs libcamera)
MV_INCLUDE ?= -I../kernel/include

FLAGS = -O2 -Wall $(INCLUDES) $(MV_INCLUDE)
CXXFLAGS_LC = -O2 -Wall -std=c++20 $(LIBCAMERA_CFLAGS) $(INCLUDES)
LIBS = $(LIBCAMERA_LIBS) -ljpeg -lm -lpthread -lasound -lmp3lame -lstdc++

LOCAL_SRC = pikrellcam.c mmalcam.c motion.c event.c display.c config.c \
			servo.c preset.c sunriset.c multicast.c audio.c \
			tcpserver.c tcpserver_mjpeg.c \
			camcontrols.c h264_nal.c annotate.c jpeg_enc.c h264_v4l2.c \
			jpeg_v4l2.c jpeg_pack.c
CXX_SRC = camera_libcamera.cpp

KRELLMLIB_SRC = $(wildcard $(addsuffix /*.c,$(LIBKRELLM_DIRS)))
SOURCES = $(LOCAL_SRC) $(KRELLMLIB_SRC)
#$(info $(SOURCES))

KRELLMLIB_DEPS = $(wildcard $(addsuffix /*.h,$(LIBKRELLM_DIRS)))
DEPS = pikrellcam.h camera.h camcontrols.h annotate.h h264_nal.h h264_v4l2.h \
		jpeg_enc.h jpeg_v4l2.h ../kernel/include/bcm2835-codec-mv.h $(KRELLMLIB_DEPS)
#$(info $(DEPS))

OBJECTS = $(addprefix $(BUILDDIR)/, $(notdir $(SOURCES:%.c=%.o))) \
		$(addprefix $(BUILDDIR)/, $(CXX_SRC:%.cpp=%.o))
#$(info $(OBJECTS))

VPATH = $(LIBKRELLM_DIRS)
$(BUILDDIR)/%.o: %.c $(DEPS)
	$(CC) -c $(FLAGS) $< -o $@

$(BUILDDIR)/%.o: %.cpp $(DEPS)
	$(CXX) -c $(CXXFLAGS_LC) $< -o $@


all: dir $(EXECUTABLE)

dir:
	mkdir -p $(BUILDDIR)

$(EXECUTABLE): $(OBJECTS)
	$(CXX) $^ -o $(EXECUTABLE) $(LIBS)

clean:
	rm -f $(BUILDDIR)/*o $(EXECUTABLE)
