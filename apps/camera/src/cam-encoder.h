/* cam-encoder: which H.264 encoder records the videos, and which sizes it holds at 30 fps.
 *
 * The video quality list is what the camera and its encoder can record. The encoders are GStreamer's: a phone's
 * hardware one (V4L2 or VA) if it works, else x264 or OpenH264 in software. Whether a hardware encoder works, and how
 * fast one is, is a property of the phone's kernel and CPU that no element reports, so it is measured: each candidate
 * encodes 120 frames of a test picture at 1080p and at 720p in a child process (`vibeos-camera --probe-encoder`, so a
 * driver that crashes takes only the child with it), a size that falls short once is measured again (a hardware
 * encoder's first session is slow), and a size counts when it encodes at least CAM_ENCODER_MIN_FPS within twice the
 * bitrate asked for (an encoder that ignores its rate control fills a phone at 150 Mbit/s). The result is kept in the
 * user's cache, keyed by the kernel and GStreamer versions, so it runs once.
 *
 * What a recording on the V4L2 encoder asks of it beyond the bitrate and the key frame interval, and whether HEVC is
 * offered, is the device's to say, as checked on it: the device layer's video.conf, [Camera] (no file, or no key:
 * off, the lines as they have always been):
 *   v4l2-rate-control=true   frame_level_rate_control_enable=1 (the Samsung MFC codes at a fixed QP without it)
 *   v4l2-profile=true        High (H.264) and Main (HEVC) in the caps (GStreamer otherwise sets Baseline)
 *   hevc=true                the HEVC encoder of the same block (cam_encoder_hevc) may record */
#pragma once

#include <gio/gio.h>

G_BEGIN_DECLS

#define CAM_ENCODER_MIN_FPS 40.0    /* a third over 30 fps: the camera and the preview run beside it */
#define CAM_ENCODER_DEVICE_CONF "/usr/share/vibeos-device/video.conf"

typedef struct {
  char     *element;                /* "v4l2h264enc", "x264enc", … or NULL: no encoder can record */
  gboolean  hd;                     /* 1280 × 720 at 30 fps */
  gboolean  fhd;                    /* 1920 × 1080 at 30 fps */
} CamEncoder;

/* the cached answer at once, or NULL until the probe has run */
const CamEncoder *cam_encoder_get   (void);
/* measures in the background if there is no answer yet; `done` runs on the main loop when there is one */
void              cam_encoder_probe (GCallback done, gpointer data);

/* how many times a probe has been started: the tests check that opening the app starts none */
guint             cam_encoder_probes_started (void);

/* the encoder chain for a bin: "<encoder with its properties> ! h264parse", for `bitrate` bits/s at 30 fps */
char             *cam_encoder_launch (const char *element, int bitrate);
/* the same for `fps` frames a second (a key frame a second), H.264 or HEVC: "… ! h265parse" for an HEVC element */
char             *cam_encoder_launch_rate (const char *element, int bitrate, int fps);
/* the HEVC encoder of the same block as an H.264 one ("v4l2h264enc" → "v4l2h265enc") where the device offers HEVC
 * and it is installed, else NULL */
const char       *cam_encoder_hevc (const char *element);
gboolean          cam_encoder_is_hevc (const char *element);
/* reads the device's [Camera] keys (CAM_ENCODER_DEVICE_CONF if `path` is NULL); else read once, on first use */
void              cam_encoder_load_device (const char *path);
/* the raw format it wants: NV12, or I420 for OpenH264 */
const char       *cam_encoder_format (const char *element);

/* the child's side: `vibeos-camera --probe-encoder ELEMENT` prints "fps1080 fps720" and exits */
int               cam_encoder_probe_main (const char *element);

G_END_DECLS
