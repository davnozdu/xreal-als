/* Low-power IMX681 ambient light sensor for XREAL One Pro.
 *
 * Modes:
 *   xreal_als           -> one-shot probe, prints "ALS <target> <lux> <Y> <exp_ms> <gain_x>"
 *   xreal_als --daemon  -> persistent daemon on /tmp/xreal_als.sock; keeps Binder IPC
 *                          connected for fast ~380ms probes with 0% idle CPU and 0 mW
 *                          camera power between probes. Frames are processed purely in RAM
 *                          (256-byte Y-plane subsample) and never saved to disk. */

#include <dlfcn.h>
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#define ALS_SOCK_PATH "/tmp/xreal_als.sock"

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

static int (*pCreate)(void) = NULL;
static int (*pRelease)(void) = NULL;
static int (*pSetCb)(void *) = NULL;
static int (*pSetRes)(int) = NULL;
static int (*pSetComp)(int) = NULL;
static int (*pStart)(void) = NULL;
static int (*pStop)(void) = NULL;
static int (*g_rel_frame)(void *) = NULL;
static int (*pGetProp)(const char *, char *, const char *) = NULL;

static volatile int g_stop_daemon = 0;
static volatile int g_done = 0;
static int    g_target = -1;
static double g_lux = 0.0, g_ym = 0.0, g_exp_ms = 0.0, g_gain_x = 0.0;
static int    g_cam_ready = 0;

static void on_sig(int sig) { (void)sig; g_stop_daemon = 1; }

static int clamp_int(int v, int lo, int hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static int camera_is_plugged(void) {
    if (!pGetProp) return 1;
    char st[32] = {0};
    if (pGetProp("sys.bsp.cam_plug_status", st, "") == 0) {
        return strcmp(st, "plug_in") == 0;
    }
    return 1;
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

static int cam_init(void) {
    if (g_cam_ready) return 0;
    if (!camera_is_plugged()) return -2;
    if (!pCreate) {
        void *lib = dlopen("/lib/librgb_camera.so", RTLD_NOW | RTLD_GLOBAL);
        if (!lib) return -1;
        pCreate     = dlsym(lib, "NRRgbCameraCreate");
        pRelease    = dlsym(lib, "NRRgbCameraRelease");
        pSetCb      = dlsym(lib, "NRRgbCameraInitSetCallback");
        pSetRes     = dlsym(lib, "NRRgbCameraInitSetImageResolution");
        pSetComp    = dlsym(lib, "NRRgbCameraInitSetCompression");
        pStart      = dlsym(lib, "NRRgbCameraStart");
        pStop       = dlsym(lib, "NRRgbCameraStop");
        g_rel_frame = dlsym(lib, "NRRgbCameraReleaseFrame");
        if (!pCreate || !pRelease || !pSetCb || !pSetRes || !pSetComp || !pStart || !pStop || !g_rel_frame)
            return -1;
    }
    if (pCreate() != 0) return -1;
    pSetCb((void *)on_frame);
    pSetRes(2);  /* 1280x720 30fps */
    pSetComp(0); /* uncompressed NV12/YUV in RAM */
    g_cam_ready = 1;
    return 0;
}

static void cam_deinit(void) {
    if (g_cam_ready && pRelease) pRelease();
    g_cam_ready = 0;
}

static int do_probe(char *out, size_t out_sz) {
    if (!camera_is_plugged()) {
        cam_deinit();
        return -2;
    }
    if (cam_init() != 0) return -1;

    g_done = 0;
    g_target = -1;
    if (pStart() != 0) {
        cam_deinit();
        return -1;
    }
    for (int i = 0; i < 60 && !g_done; i++) usleep(20000);
    pStop();

    if (!g_done) return -1;
    return snprintf(out, out_sz, "ALS %d %.3f %.1f %.2f %.2f\n",
                    g_target, g_lux, g_ym, g_exp_ms, g_gain_x);
}

static int run_daemon(void) {
    signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, on_sig);
    signal(SIGINT, on_sig);

    int sfd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (sfd < 0) return 1;

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, ALS_SOCK_PATH, sizeof(addr.sun_path) - 1);
    unlink(ALS_SOCK_PATH);
    if (bind(sfd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(sfd, 4) != 0) {
        close(sfd);
        return 1;
    }

    /* Pre-connect Binder IPC once so subsequent probes skip Create/Register (~70ms saved) */
    (void)cam_init();

    while (!g_stop_daemon) {
        int cfd = accept(sfd, NULL, NULL);
        if (cfd < 0) continue;
        char resp[128];
        int len = do_probe(resp, sizeof(resp));
        if (len > 0) {
            ssize_t wr = write(cfd, resp, (size_t)len);
            (void)wr;
        }
        close(cfd);
    }

    cam_deinit();
    close(sfd);
    unlink(ALS_SOCK_PATH);
    return 0;
}

int main(int argc, char **argv) {
    int daemon_mode = (argc > 1 && strcmp(argv[1], "--daemon") == 0);

    int out_fd = dup(1);
    int devnull = open("/dev/null", O_WRONLY);
    if (devnull >= 0) {
        dup2(devnull, 1);
        dup2(devnull, 2);
        close(devnull);
    }

    void *plib = dlopen("/lib/libproperty_service.so", RTLD_NOW | RTLD_GLOBAL);
    if (plib) pGetProp = dlsym(plib, "GetPropertyWrapper");

    if (daemon_mode) {
        if (out_fd >= 0) close(out_fd);
        return run_daemon();
    }

    char resp[128];
    int len = do_probe(resp, sizeof(resp));
    cam_deinit();
    if (len > 0 && out_fd >= 0) {
        ssize_t wr = write(out_fd, resp, (size_t)len);
        (void)wr;
    }
    if (out_fd >= 0) close(out_fd);
    return len > 0 ? 0 : 1;
}
