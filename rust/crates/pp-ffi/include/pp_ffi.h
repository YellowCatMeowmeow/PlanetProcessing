#ifndef PLANETPROCESSING_PP_FFI_H
#define PLANETPROCESSING_PP_FFI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef int32_t PpStatus;
enum {
    PP_OK = 0,
    PP_INVALID_ARGUMENT = 1,
    PP_IO_ERROR = 2,
    PP_INVALID_DATA = 3,
    PP_NOT_FOUND = 4,
    PP_NO_TIMESTAMP = 5,
    PP_INTERNAL_ERROR = 6,
    PP_CANCELLED = 7,
    PP_GPU_ERROR = 8
};
enum {
    PP_COMPUTE_AUTO = 0,
    PP_COMPUTE_CPU = 1,
    PP_COMPUTE_GPU = 2
};

typedef struct {
    uint32_t vendor_id, device_id;
    char name[128], backend[16], device_type[24], driver[128], driver_info[128];
} PpGpuAdapter;

typedef struct {
    uint32_t frame_count, width, height, channels, bit_depth, color_id;
    uint32_t big_endian_pixels, has_frame_utc;
    uint64_t start_local_ticks, start_utc_ticks, first_frame_utc_ticks, last_frame_utc_ticks;
} PpSerInfo;

/* Returned version string is read-only and valid for the program lifetime. */
const char *pp_ffi_version(void);
uint32_t pp_compute_policy_from_env(void);
uint32_t pp_compute_profile_current(void);
PpStatus pp_compute_launch_probe(uint32_t kind);
/* Order matches launch probe kinds 1..5: USM, wavelet, Wiener, RL, derotation. */
typedef struct { double ms[5]; } PpLaunchTimes;
PpStatus pp_calibrate_compute(uint32_t force, PpLaunchTimes launch);
void pp_set_sequence_length(size_t count);
size_t pp_gpu_adapter_count(void);
PpStatus pp_gpu_adapter_info(size_t index, PpGpuAdapter *output);

/* Paths are NUL-terminated UTF-8. Outputs are written only on PP_OK.
   Frame indices start at zero. Raw SER timestamps are 100 ns ticks from
   0001-01-01, matching the existing engine. Subtract
   UINT64_C(504911232000000000) for Windows FILETIME (zero at 1601-01-01).
   Zero in the overview denotes a missing timestamp. */
PpStatus pp_ser_info(const char *path, PpSerInfo *output);
PpStatus pp_ser_frame_utc(const char *path, uint32_t index, uint64_t *output);

typedef struct {
    const float *input;
    float *output;
    size_t sample_count;
    uint32_t width, height, channels;
} PpImageBuffers;

typedef struct {
    double cx, cy, rx, ry, angle_rad, inset, feather;
} PpLimb;

/* Callbacks run on the calling thread. Return zero to cancel; do not throw or
   call a sharpening function from inside the callback. */
typedef int32_t (*PpProgress)(uint32_t done, uint32_t total, void *user);
typedef struct {
    const PpLimb *limb;
    const PpLimb *luminance_limb;
    PpProgress progress;
    void *user;
} PpSharpenOptions;

typedef struct {
    uint32_t backend, adapter_index; /* PP_COMPUTE_CPU/GPU; CPU index is UINT32_MAX. */
} PpComputeResult;

enum { PP_WAVELET_BANDS = 0, PP_WAVELET_LAYERS = 1, PP_WAVELET_RWV = 2 };
typedef struct {
    uint32_t mode, linked;
    double hf_size, hf_gain, lf_size, lf_gain, noise;
    double gains[6], sigma[6], denoise[6];
} PpWavelet;

typedef struct {
    double sigma, blend;
    uint32_t iterations, dark_mask, deringing, psf_width, psf_height;
    const float *psf; /* Null selects the Gaussian; otherwise row-major mono. */
} PpRichardsonLucy;

typedef struct {
    double strength, psf;
} PpWiener;

enum { PP_USM_CLASSIC = 0, PP_USM_FIXED = 1, PP_USM_ADAPTIVE = 2 };
typedef struct {
    uint32_t mode;
    double sigma, amount, min_gain, max_gain, threshold, width;
} PpUnsharp;

/* Float buffers contain width*height*channels samples, tightly packed in
   row-major order, with 1 (mono) or 3 (interleaved RGB) channels. Input and
   output may be the same buffer. Keep all pointers valid for the call.
   Options and actual are optional; outputs are written only on PP_OK. */
PpStatus pp_wavelet(const PpImageBuffers *, const PpWavelet *, const PpSharpenOptions *, PpComputeResult *actual);
PpStatus pp_richardson_lucy(const PpImageBuffers *, const PpRichardsonLucy *, const PpSharpenOptions *, PpComputeResult *actual);
PpStatus pp_wiener(const PpImageBuffers *, const PpWiener *, const PpSharpenOptions *, PpComputeResult *actual);
PpStatus pp_unsharp(const PpImageBuffers *, const PpUnsharp *, const PpSharpenOptions *, PpComputeResult *actual);
/* Adjustment on an opaque canvas. Optional ellipse uses a centered linear feather.
   Modes 0..8: normal, screen, multiply, overlay, softlight, lighten, darken, add, difference. */
PpStatus pp_blend_adjustment(const PpImageBuffers *, const float *enhanced, const PpLimb *ellipse,
                             uint32_t mode, float opacity, uint32_t invert, PpComputeResult *actual);
PpStatus pp_protect_limb(const PpImageBuffers *, const float *enhanced, const PpLimb *, PpComputeResult *actual);

typedef struct {
    double cx, cy, rx, ry, cos_pa, sin_pa, cos_lat, sin_lat;
} PpRotationDisk;
typedef struct {
    PpRotationDisk disk, reference;
    double limb_darkening;
    uint32_t width, height, channels;
} PpRotationCanvas;
typedef struct PpRotation PpRotation;

/* Keep one handle per job. Only the frame passed to push is borrowed, and
   only until push returns. After PP_GPU_ERROR restart with cpu_only=1 and
   replay the inputs in order. Free the handle after finish or any failure. */
PpStatus pp_rotation_begin(const PpRotationCanvas *, size_t frames, uint32_t cpu_only, PpRotation **);
PpStatus pp_rotation_push(PpRotation *, const float *input, size_t sample_count,
                         uint32_t width, uint32_t height, uint32_t channels,
                         const PpRotationDisk *, double angle, double weight);
PpStatus pp_rotation_finish(PpRotation *, const float *reference, float *output, size_t sample_count, PpComputeResult *actual);
void pp_rotation_free(PpRotation *);

enum {
    PP_SPATIAL_KERNEL = 0, PP_SPATIAL_GAUSSIAN = 1, PP_SPATIAL_MEDIAN = 2,
    PP_SPATIAL_IMPULSE = 3, PP_SPATIAL_BILATERAL = 4, PP_SPATIAL_CHROMA = 5,
    PP_SPATIAL_COLOR_DENOISE = 6
};
typedef struct {
    uint32_t mode, radius, use_detail_gain;
    float sigma, range, threshold, offset, weights[25];
    double detail_gain, saturation, gain;
} PpSpatial;

enum {
    PP_STRETCH_MIDTONES = 0, PP_STRETCH_AUTO = 1, PP_STRETCH_LEVELS = 2,
    PP_STRETCH_GAMMA = 3, PP_STRETCH_NORMALIZE = 4
};
typedef struct {
    uint32_t mode;
    int32_t channel; /* Negative is all channels. */
    double black, white, midtones, gamma, gain, offset, blend, black_percent, white_percent, low, high;
} PpStretch;

typedef struct { double x, y; } PpCurvePoint;
typedef struct { float dx, dy, scale; } PpChannelShift;
typedef struct { uint32_t x, y, width, height; } PpRect;
typedef struct { double white[3], background[3], gain[3], offset[3]; } PpColorReport;
typedef struct { uint32_t x, y, size; } PpBackgroundSample;
typedef struct { double center, x, y, rms, target; } PpBackgroundPlane;
typedef struct { double values[3]; } PpBackgroundLevels;
enum { PP_BACKGROUND_CENTER = 0, PP_BACKGROUND_NEUTRAL = 1, PP_BACKGROUND_ZERO = 2 };

PpStatus pp_spatial_filter(const PpImageBuffers *, const PpSpatial *, PpComputeResult *actual);
PpStatus pp_curve(const PpImageBuffers *, const PpCurvePoint *, size_t knots, uint32_t smooth);
PpStatus pp_stretch(const PpImageBuffers *, const PpStretch *);
PpStatus pp_rgb_shift(const PpImageBuffers *, const PpChannelShift shifts[2], uint32_t cubic);
PpStatus pp_color_calibrate(const PpImageBuffers *, const PpRect *white, const PpRect *background, PpColorReport *);
/* Optional report arrays hold three planes and three medians per input sample. */
PpStatus pp_background_plane(const PpImageBuffers *, const PpBackgroundSample *, size_t samples,
                             uint32_t mode, double strength, PpBackgroundPlane planes[3], PpBackgroundLevels *levels);

#ifdef __cplusplus
}
#endif

#endif
