/* Lightweight one-shot IMX681 ambient light sensor helper for xreal_launcher.
 * Runs in its own process so Linux Binder (/dev/binder) and MMZ mappings are
 * completely isolated from xreal_launcher and freed cleanly on exit (~0.45s). */

#include <dlfcn.h>
#include <fcntl.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    void     *vir_addr;   /* +0x00 */
    uint32_t  data_size;  /* +0x08 */
    uint32_t  width;      /* +0x0c */
    uint32_t  height;     /* +0x10 */
    uint32_t  stride;     /* +0x14 */
    uint64_t  timestamp;  /* +0x18 */
    uint32_t  exp_ns;     /* +0x20 */
    uint32_t  reserved;   /* +0x24 */
    uint32_t  gain;       /* +0x28 */
    uint32_t  frame_id;   /* +0x2c */
} als_rgb_frame_t;

static int (*g_rel_frame)(void *) = NULL;
static volatile int g_done = 0;
static int    g_target = -1;
static double g_lux = 0.0, g_ym = 0.0, g_exp_ms = 0.0, g_gain_x = 0.0;

static int clamp_int(int v, int lo, int hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static void on_frame(const als_rgb_frame_t *info, uint32_t arg1, uint64_t phy,
                     int flag, const void *ext, void *handle) {
    (void)arg1; (void)phy; (void)flag; (void)ext;
    if (!g_done && info && info->vir_addr) {
        const uint8_t *y = (const uint8_t *)info->vir_addr;
        uint32_t w = (info->width >= 320 && info->width <= 4096) ? info->width : 1280;
        uint32_t h = (info->height >= 240 && info->height <= 3072) ? info->height : 720;
        uint32_t stride = (info->stride >= w && info->stride <= 8192) ? info->stride : w;
        uint64_t sum = 0;
        int cnt = 0;
        for (int r = 1; r <= 16; r++) {
            uint32_t yy = (uint32_t)r * h / 17;
            for (int c = 1; c <= 16; c++) {
                uint32_t xx = ((uint32_t)c * w / 17) & ~1u;
                sum += y[yy * stride + xx];
                cnt++;
            }
        }
        double ym = cnt > 0 ? (double)sum / (double)cnt : 0.0;
        double exp_ms = info->exp_ns > 0 ? (double)info->exp_ns / 1000000.0 : 33.3;
        double gain_x = info->gain > 0 ? (double)info->gain / 256.0 : 1.0;
        if (exp_ms < 0.05) exp_ms = 0.05;
        if (gain_x < 0.25) gain_x = 0.25;
        double lux = (ym < 1.0 ? 1.0 : ym) / (exp_ms * gain_x);

        /* Map log2(lux) from [-3.6 (dark), +5.3 (daylight)] -> OLED [100..500] */
        double ev = log(lux) / 0.6931471805599453;
        double t = (ev - (-3.6)) / (5.3 - (-3.6));
        if (t < 0.0) t = 0.0;
        if (t > 1.0) t = 1.0;
        int target = 100 + (int)(t * 400.0 + 0.5);
        g_target = clamp_int(((target + 5) / 10) * 10, 100, 500);
        g_lux = lux;
        g_ym = ym;
        g_exp_ms = exp_ms;
        g_gain_x = gain_x;
        g_done = 1;
    }
    if (g_rel_frame) g_rel_frame(handle);
}

int main(void) {
    /* Save real stdout fd so librgb_camera logs don't pollute our 1-line output */
    int out_fd = dup(1);
    int devnull = open("/dev/null", O_WRONLY);
    if (devnull >= 0) {
        dup2(devnull, 1);
        dup2(devnull, 2);
        close(devnull);
    }

    /* Check camera plug status before touching Binder/ISP so units without
     * XREAL Eye exit immediately with 0 overhead. */
    void *plib = dlopen("/lib/libproperty_service.so", RTLD_NOW | RTLD_GLOBAL);
    if (plib) {
        int (*pGetProp)(const char *, char *, const char *) = dlsym(plib, "GetPropertyWrapper");
        if (pGetProp) {
            char st[32] = {0};
            if (pGetProp("sys.bsp.cam_plug_status", st, "") == 0 && strcmp(st, "plug_in") != 0) {
                if (out_fd >= 0) close(out_fd);
                return 2;
            }
        }
    }

    void *lib = dlopen("/lib/librgb_camera.so", RTLD_NOW | RTLD_GLOBAL);
    if (!lib) return 1;

    int (*pCreate)(void) = dlsym(lib, "NRRgbCameraCreate");
    int (*pRelease)(void) = dlsym(lib, "NRRgbCameraRelease");
    int (*pSetCb)(void *) = dlsym(lib, "NRRgbCameraInitSetCallback");
    int (*pSetRes)(int) = dlsym(lib, "NRRgbCameraInitSetImageResolution");
    int (*pSetComp)(int) = dlsym(lib, "NRRgbCameraInitSetCompression");
    int (*pStart)(void) = dlsym(lib, "NRRgbCameraStart");
    int (*pStop)(void) = dlsym(lib, "NRRgbCameraStop");
    g_rel_frame = dlsym(lib, "NRRgbCameraReleaseFrame");

    if (pCreate && pRelease && pSetCb && pSetRes && pSetComp && pStart && pStop && g_rel_frame) {
        if (pCreate() == 0) {
            pSetCb((void *)on_frame);
            pSetRes(2);  /* 1280x720 30fps */
            pSetComp(0); /* uncompressed NV12/YUV */
            if (pStart() == 0) {
                for (int i = 0; i < 60 && !g_done; i++) usleep(20000);
                pStop();
            }
            pRelease();
        }
    }

    if (g_done && out_fd >= 0) {
        char buf[128];
        int len = snprintf(buf, sizeof(buf), "ALS %d %.3f %.1f %.2f %.2f\n",
                           g_target, g_lux, g_ym, g_exp_ms, g_gain_x);
        if (len > 0) {
            ssize_t wr = write(out_fd, buf, (size_t)len);
            (void)wr;
        }
    }
    if (out_fd >= 0) close(out_fd);
    return g_done ? 0 : 1;
}
