/* PiKrellCam - camera backend on libcamera (see camera.h)
|
|  One camera (the first libcamera finds), two YUV420 streams in one request:
|  VideoRecording (main) and Viewfinder (lores). Every request owns one buffer
|  of each stream, so the request index is the buffer index the H.264 encoder
|  keeps its dmabuf import for.
|
|  This file is part of PiKrellCam (GPL-3.0-or-later).
*/
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <ctype.h>
#include <stdlib.h>
#include <linux/dma-buf.h>

#include <map>
#include <memory>
#include <mutex>
#include <vector>

#include <libcamera/libcamera.h>

#include "camera.h"

extern "C" void log_printf(char *fmt, ...);
#define LOG(...) log_printf((char *) __VA_ARGS__)

using namespace libcamera;

namespace {

struct Mapping
	{
	void	*base;
	size_t	size;
	};

struct State
	{
	std::unique_ptr<CameraManager>			manager;
	std::shared_ptr<Camera>					camera;
	std::unique_ptr<CameraConfiguration>	config;
	std::unique_ptr<FrameBufferAllocator>	allocator;
	std::vector<std::unique_ptr<Request>>	requests;
	std::vector<CamFrame>					frames;		/* one per request */
	std::map<int, Mapping>					mappings;	/* by dmabuf fd */
	Stream		*main_stream = nullptr, *lores_stream = nullptr;
	CamFrameHandler	handler = nullptr;
	bool		acquired = false, running = false;

	std::mutex	control_lock;
	ControlList	pending;		/* for the next request */
	ControlList	all;			/* everything set so far: for a restart */
	};

State st;

int
frame_index(Request *request)
	{
	return (int) request->cookie();
	}

void *
map_fd(int fd)
	{
	auto it = st.mappings.find(fd);

	if (it != st.mappings.end())
		return it->second.base;
	off_t size = lseek(fd, 0, SEEK_END);
	if (size <= 0)
		return nullptr;
	void *base = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (base == MAP_FAILED)
		return nullptr;
	st.mappings[fd] = { base, (size_t) size };
	return base;
	}

bool
fill_planes(CamPlanes *p, FrameBuffer *buffer, const StreamConfiguration &cfg)
	{
	auto planes = buffer->planes();

	if (planes.size() != 3)
		return false;
	/* All three planes in one dmabuf, one after the other (what the H.264
	|  encoder needs: it takes one contiguous YUV420 plane). */
	int fd = planes[0].fd.get();
	if (planes[1].fd.get() != fd || planes[2].fd.get() != fd)
		return false;
	uint8_t *base = (uint8_t *) map_fd(fd);
	if (!base)
		return false;
	p->fd = fd;
	p->offset = planes[0].offset;
	p->length = planes[2].offset + planes[2].length - planes[0].offset;
	p->img.y = base + planes[0].offset;
	p->img.u = base + planes[1].offset;
	p->img.v = base + planes[2].offset;
	p->img.stride_y = (int) cfg.stride;
	p->img.stride_uv = (int) cfg.stride / 2;
	p->img.width = (int) cfg.size.width;
	p->img.height = (int) cfg.size.height;
	return true;
	}

void
request_complete(Request *request)
	{
	if (request->status() == Request::RequestCancelled || !st.running)
		return;

	CamFrame *f = &st.frames[frame_index(request)];
	const ControlList &meta = request->metadata();
	auto ts = meta.get(controls::SensorTimestamp);

	f->timestamp_us = ts ? (uint64_t) *ts / 1000
				: request->buffers().at(st.main_stream)->metadata().timestamp / 1000;
	f->sequence = request->buffers().at(st.main_stream)->metadata().sequence;
	if (st.handler)
		st.handler(f);
	else
		cam_release(f);
	}

void
set_control(unsigned id, const ControlValue &value)
	{
	std::lock_guard<std::mutex> lock(st.control_lock);

	st.pending.set(id, value);
	st.all.set(id, value);
	}

void
unmap_all()
	{
	for (auto &m : st.mappings)
		munmap(m.second.base, m.second.size);
	st.mappings.clear();
	}

/* Bits per pixel of a raw Bayer / mono format from its name: "SGBRG10_CSI2P" -> 10.
|  0 for what is not a raw sensor format. */
int
raw_bit_depth(const PixelFormat &format)
	{
	std::string name = format.toString();
	size_t i = 0;

	while (i < name.size() && isalpha((unsigned char) name[i]))
		++i;
	if (i == 0 || i >= name.size() || !isdigit((unsigned char) name[i]))
		return 0;
	return atoi(name.c_str() + i);
	}

/* The sensor's readout modes with their highest frame rates: each raw size is
|  configured once and the frame duration limit read back (what
|  rpicam-hello --list-cameras does). Needs the camera acquired, not started. */
std::vector<CcSensorMode>
list_sensor_modes()
	{
	std::vector<CcSensorMode> modes;
	std::unique_ptr<CameraConfiguration> raw =
			st.camera->generateConfiguration({ StreamRole::Raw });

	if (!raw || raw->size() != 1)
		return modes;
	StreamConfiguration &rc = raw->at(0);
	const StreamFormats formats = rc.formats();

	for (const PixelFormat &pf : formats.pixelformats())
		{
		int depth = raw_bit_depth(pf);

		if (depth <= 0)
			continue;
		for (const Size &size : formats.sizes(pf))
			{
			bool known = false;

			for (const CcSensorMode &m : modes)
				known |= m.width == (int) size.width && m.height == (int) size.height
				         && m.bit_depth == depth;
			if (known)
				continue;
			rc.pixelFormat = pf;
			rc.size = size;
			raw->sensorConfig = SensorConfiguration();
			raw->sensorConfig->bitDepth = depth;
			raw->sensorConfig->outputSize = size;
			if (raw->validate() == CameraConfiguration::Invalid
			    || st.camera->configure(raw.get()))
				continue;
			auto it = st.camera->controls().find(&controls::FrameDurationLimits);
			if (it == st.camera->controls().end())
				continue;
			int64_t min_us = it->second.min().get<int64_t>();
			modes.push_back({ (int) size.width, (int) size.height, depth,
			                  min_us > 0 ? 1e6f / (float) min_us : 0.0f });
			}
		}
	return modes;
	}

}  // namespace

extern "C" int
cam_init(char *model, size_t model_len, int *max_width, int *max_height)
	{
	if (!st.manager)
		{
		st.manager = std::make_unique<CameraManager>();
		if (st.manager->start())
			{
			LOG("libcamera: camera manager does not start\n");
			st.manager.reset();
			return -1;
			}
		}
	if (st.manager->cameras().empty())
		{
		LOG("libcamera: no camera found\n");
		return -1;
		}
	st.camera = st.manager->cameras()[0];

	const ControlList &props = st.camera->properties();
	auto name = props.get(properties::Model);
	std::string model_name = name ? std::string(*name) : std::string("unknown");
	snprintf(model, model_len, "%s", model_name.c_str());
	/* The active pixel area: what the old camera_info's max_width / max_height were */
	auto areas = props.get(properties::PixelArrayActiveAreas);
	auto area = props.get(properties::PixelArrayArea);
	Size full = areas && !areas->empty() ? (*areas)[0].size()
	          : (area ? area->size() : Size());
	*max_width = (int) full.width;
	*max_height = (int) full.height;
	return 0;
	}

extern "C" int
cam_start(CamConfig *c, CamFrameHandler handler)
	{
	if (!st.camera)
		return -1;
	if (!st.acquired)
		{
		if (st.camera->acquire())
			{
			LOG("libcamera: camera is in use by another program\n");
			return -1;
			}
		st.acquired = true;
		}

	/* Choose the sensor mode by frame rate too (libcamera alone goes by size). */
	std::vector<CcSensorMode> modes = list_sensor_modes();
	int mode = cc_choose_sensor_mode(modes.data(), (int) modes.size(),
	                                 c->video_width, c->video_height, c->fps);
	for (size_t i = 0; i < modes.size(); ++i)
		LOG("libcamera: sensor mode %dx%d %d bit, up to %.1f fps%s\n",
				modes[i].width, modes[i].height, modes[i].bit_depth, modes[i].max_fps,
				(int) i == mode ? "  <- used" : "");
	if (mode < 0 && !modes.empty())
		LOG("libcamera: no sensor mode does %dx%d at %d fps, libcamera chooses\n",
				c->video_width, c->video_height, c->fps);

	st.config = st.camera->generateConfiguration({ StreamRole::VideoRecording,
	                                               StreamRole::Viewfinder });
	if (!st.config || st.config->size() != 2)
		{
		LOG("libcamera: no configuration with a video and a preview stream\n");
		return -1;
		}
	StreamConfiguration &main = st.config->at(0);
	StreamConfiguration &lores = st.config->at(1);
	/* The H.264 encoder takes BT.709 for HD, BT.601 below (as rpicam-vid) */
	ColorSpace cs = c->video_width >= 1280 ? ColorSpace::Rec709 : ColorSpace::Smpte170m;

	main.pixelFormat = formats::YUV420;
	main.size = Size(c->video_width, c->video_height);
	main.bufferCount = c->n_buffers;
	main.colorSpace = cs;
	lores.pixelFormat = formats::YUV420;
	lores.size = Size(c->lores_width, c->lores_height);
	lores.bufferCount = c->n_buffers;
	lores.colorSpace = cs;

	if (c->hflip && c->vflip)
		st.config->orientation = Orientation::Rotate180;
	else if (c->hflip)
		st.config->orientation = Orientation::Rotate0Mirror;
	else if (c->vflip)
		st.config->orientation = Orientation::Rotate180Mirror;
	else
		st.config->orientation = Orientation::Rotate0;

	if (mode >= 0)
		{
		st.config->sensorConfig = SensorConfiguration();
		st.config->sensorConfig->bitDepth = modes[mode].bit_depth;
		st.config->sensorConfig->outputSize = Size(modes[mode].width, modes[mode].height);
		}

	CameraConfiguration::Status status = st.config->validate();
	if (status == CameraConfiguration::Invalid)
		{
		LOG("libcamera: configuration %dx%d + %dx%d is not possible\n",
				c->video_width, c->video_height, c->lores_width, c->lores_height);
		return -1;
		}
	if (status == CameraConfiguration::Adjusted)
		LOG("libcamera: configuration adjusted to %s + %s\n",
				main.toString().c_str(), lores.toString().c_str());
	if (main.pixelFormat != formats::YUV420 || lores.pixelFormat != formats::YUV420)
		{
		LOG("libcamera: camera gives no YUV420\n");
		return -1;
		}
	if (st.camera->configure(st.config.get()))
		{
		LOG("libcamera: configure failed\n");
		return -1;
		}

	st.main_stream = main.stream();
	st.lores_stream = lores.stream();
	c->video_width = (int) main.size.width;
	c->video_height = (int) main.size.height;
	c->lores_width = (int) lores.size.width;
	c->lores_height = (int) lores.size.height;
	c->main_stride = (int) main.stride;
	c->lores_stride = (int) lores.stride;

	st.allocator = std::make_unique<FrameBufferAllocator>(st.camera);
	if (st.allocator->allocate(st.main_stream) < 0 || st.allocator->allocate(st.lores_stream) < 0)
		{
		LOG("libcamera: buffer allocation failed\n");
		cam_stop();
		return -1;
		}
	const auto &main_buffers = st.allocator->buffers(st.main_stream);
	const auto &lores_buffers = st.allocator->buffers(st.lores_stream);
	size_t n = std::min(main_buffers.size(), lores_buffers.size());

	st.frames.assign(n, CamFrame());
	st.requests.clear();
	for (size_t i = 0; i < n; ++i)
		{
		std::unique_ptr<Request> request = st.camera->createRequest(i);
		CamFrame *f = &st.frames[i];

		if (!request
		    || request->addBuffer(st.main_stream, main_buffers[i].get())
		    || request->addBuffer(st.lores_stream, lores_buffers[i].get())
		    || !fill_planes(&f->main, main_buffers[i].get(), main)
		    || !fill_planes(&f->lores, lores_buffers[i].get(), lores))
			{
			LOG("libcamera: request %zu cannot be set up\n", i);
			cam_stop();
			return -1;
			}
		f->index = (int) i;
		f->priv = request.get();
		st.requests.push_back(std::move(request));
		}
	c->n_buffers = (int) n;

	ControlList start_controls(controls::controls);
	int64_t frame_us = 1000000 / (c->fps > 0 ? c->fps : 30);
	start_controls.set(controls::FrameDurationLimits,
			std::span<const int64_t, 2>({ frame_us, frame_us }));
	{
		std::lock_guard<std::mutex> lock(st.control_lock);
		start_controls.merge(st.all, ControlList::MergePolicy::OverwriteExisting);
		st.pending.clear();
	}

	st.handler = handler;
	st.camera->requestCompleted.connect(request_complete);
	st.running = true;
	if (st.camera->start(&start_controls))
		{
		LOG("libcamera: camera start failed\n");
		st.running = false;
		cam_stop();
		return -1;
		}
	for (auto &request : st.requests)
		st.camera->queueRequest(request.get());

	LOG("libcamera: %s main %s stride %u, lores %s stride %u, %d buffers, %d fps\n",
			st.camera->id().c_str(), main.size.toString().c_str(), main.stride,
			lores.size.toString().c_str(), lores.stride, (int) n, c->fps);
	return 0;
	}

extern "C" void
cam_stop(void)
	{
	if (!st.camera)
		return;
	if (st.running)
		{
		st.running = false;
		st.camera->stop();
		}
	st.camera->requestCompleted.disconnect(request_complete);
	st.requests.clear();
	st.frames.clear();
	unmap_all();
	if (st.allocator)
		{
		if (st.main_stream)
			st.allocator->free(st.main_stream);
		if (st.lores_stream)
			st.allocator->free(st.lores_stream);
		st.allocator.reset();
		}
	st.config.reset();
	st.main_stream = st.lores_stream = nullptr;
	if (st.acquired)
		{
		st.camera->release();
		st.acquired = false;
		}
	}

extern "C" void
cam_release(CamFrame *frame)
	{
	if (!st.running || !frame || !frame->priv)
		return;
	Request *request = (Request *) frame->priv;

	request->reuse(Request::ReuseBuffers);
	{
		std::lock_guard<std::mutex> lock(st.control_lock);
		if (!st.pending.empty())
			{
			request->controls().merge(st.pending, ControlList::MergePolicy::OverwriteExisting);
			st.pending.clear();
			}
	}
	st.camera->queueRequest(request);
	}

extern "C" void
cam_sync(CamPlanes *p, int begin, int write)
	{
	struct dma_buf_sync sync;

	sync.flags = (begin ? DMA_BUF_SYNC_START : DMA_BUF_SYNC_END)
	           | (write ? DMA_BUF_SYNC_RW : DMA_BUF_SYNC_READ);
	while (ioctl(p->fd, DMA_BUF_IOCTL_SYNC, &sync) < 0 && errno == EINTR)
		;
	}

extern "C" void
cam_set_float(CamControl id, float value)
	{
	switch (id)
		{
		case CAM_BRIGHTNESS:     set_control(controls::BRIGHTNESS, value); break;
		case CAM_CONTRAST:       set_control(controls::CONTRAST, value); break;
		case CAM_SATURATION:     set_control(controls::SATURATION, value); break;
		case CAM_SHARPNESS:      set_control(controls::SHARPNESS, value); break;
		case CAM_EXPOSURE_VALUE: set_control(controls::EXPOSURE_VALUE, value); break;
		case CAM_ANALOGUE_GAIN:
			if (value > 0.0f)
				{
				set_control(controls::ANALOGUE_GAIN_MODE, (int32_t) controls::AnalogueGainModeManual);
				set_control(controls::ANALOGUE_GAIN, value);
				}
			else
				set_control(controls::ANALOGUE_GAIN_MODE, (int32_t) controls::AnalogueGainModeAuto);
			break;
		default:
			LOG("cam_set_float: control %d is not a float\n", (int) id);
			break;
		}
	}

extern "C" void
cam_set_int(CamControl id, int value)
	{
	switch (id)
		{
		case CAM_EXPOSURE_TIME:
			if (value > 0)
				{
				set_control(controls::EXPOSURE_TIME_MODE, (int32_t) controls::ExposureTimeModeManual);
				set_control(controls::EXPOSURE_TIME, (int32_t) value);
				}
			else
				set_control(controls::EXPOSURE_TIME_MODE, (int32_t) controls::ExposureTimeModeAuto);
			break;
		case CAM_AE_ENABLE:        set_control(controls::AE_ENABLE, value != 0); break;
		case CAM_AE_EXPOSURE_MODE: set_control(controls::AE_EXPOSURE_MODE, (int32_t) value); break;
		case CAM_AE_METERING_MODE: set_control(controls::AE_METERING_MODE, (int32_t) value); break;
		case CAM_AWB_ENABLE:       set_control(controls::AWB_ENABLE, value != 0); break;
		case CAM_AWB_MODE:         set_control(controls::AWB_MODE, (int32_t) value); break;
		default:
			LOG("cam_set_int: control %d is not an int\n", (int) id);
			break;
		}
	}

extern "C" void
cam_set_crop(const CcCrop *crop)
	{
	if (!st.camera)
		return;
	auto max = st.camera->properties().get(properties::ScalerCropMaximum);
	Rectangle area;

	if (max)
		area = *max;
	else
		{
		auto full = st.camera->properties().get(properties::PixelArrayArea);
		if (!full)
			return;
		area = *full;
		}
	Rectangle r(area.x + (int) (crop->x * area.width),
	            area.y + (int) (crop->y * area.height),
	            (unsigned) (crop->width * area.width),
	            (unsigned) (crop->height * area.height));
	set_control(controls::SCALER_CROP, r);
	}

extern "C" uint64_t
cam_clock_us(void)
	{
	struct timespec ts;

	clock_gettime(CLOCK_BOOTTIME, &ts);
	return (uint64_t) ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
	}
