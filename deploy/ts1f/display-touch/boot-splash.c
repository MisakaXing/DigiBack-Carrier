/* Draw the approved splash and animate its ring through the DRM/X11 handoff. */
#define _GNU_SOURCE
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include <drm_mode.h>
#include <jpeglib.h>
#include "../../../qt/boot_spinner.h"

#define RUNTIME "/run/phaseone-boot-splash/"
#define WIDTH BOOT_SPLASH_WIDTH
#define HEIGHT BOOT_SPLASH_HEIGHT
#define TOUCH_PREFERENCES "/root/.config/PhaseOne/TouchShell.conf"

struct image { unsigned int width, height; uint8_t *pixels; };

static bool saved_reverse(void)
{
    FILE *file = fopen(TOUCH_PREFERENCES, "r");
    if (!file)
        return false;
    char *line = NULL;
    size_t capacity = 0;
    bool general = false, reverse = false;
    while (getline(&line, &capacity, file) >= 0) {
        line[strcspn(line, "\r\n")] = '\0';
        if (line[0] == '[')
            general = !strcmp(line, "[General]");
        else if (general && !strncmp(line, "reverse=", 8))
            reverse = !strcmp(line + 8, "true");
    }
    free(line);
    fclose(file);
    return reverse;
}

static struct image read_image(const char *path)
{
    struct image image = {0};
    FILE *file = fopen(path, "rb");
    if (!file)
        return image;
    struct jpeg_decompress_struct jpg;
    struct jpeg_error_mgr errors;
    jpg.err = jpeg_std_error(&errors);
    jpeg_create_decompress(&jpg);
    jpeg_stdio_src(&jpg, file);
    jpeg_read_header(&jpg, TRUE);
    jpg.out_color_space = JCS_RGB;
    if (jpg.image_width > WIDTH || jpg.image_height > HEIGHT)
        goto done;
    jpeg_start_decompress(&jpg);
    image.width = jpg.output_width;
    image.height = jpg.output_height;
    image.pixels = malloc((size_t)image.width * image.height * 3);
    if (!image.pixels)
        goto done;
    while (jpg.output_scanline < jpg.output_height) {
        JSAMPROW row = image.pixels + (size_t)jpg.output_scanline * image.width * 3;
        jpeg_read_scanlines(&jpg, &row, 1);
    }
    jpeg_finish_decompress(&jpg);
done:
    jpeg_destroy_decompress(&jpg);
    fclose(file);
    return image;
}

static uint32_t pixel(const struct image *image, unsigned int x, unsigned int y)
{
    const uint8_t *rgb = image->pixels + 3 * ((size_t)(y * image->height / HEIGHT) *
                           image->width + x * image->width / WIDTH);
    return (uint32_t)rgb[0] << 16 | (uint32_t)rgb[1] << 8 | rgb[2];
}

/* Rotate the ring's patch only. Blend into the original background past
   its outer edge, leaving the text and the rest of the picture untouched. */
static void render_spinner(const struct image *image, uint32_t ring[BOOT_SPINNER_SIZE][BOOT_SPINNER_SIZE])
{
    const double angle = boot_spinner_turn() * (2 * M_PI);
    const double c = cos(angle), s = sin(angle);
    const int r = BOOT_SPINNER_RADIUS, outer = r * r, inner = (r - 6) * (r - 6);
    for (int y = -r; y < r; ++y) {
        for (int x = -r; x < r; ++x) {
            const int distance = x * x + y * y;
            uint32_t value;
            if (distance >= outer) {
                value = pixel(image, BOOT_SPINNER_X + x, BOOT_SPINNER_Y + y);
            } else {
                const int sx = BOOT_SPINNER_X + (int)lround(c * x + s * y);
                const int sy = BOOT_SPINNER_Y + (int)lround(-s * x + c * y);
                value = pixel(image, sx, sy);
                if (distance > inner) {
                    const uint32_t background = pixel(image, BOOT_SPINNER_X + x, BOOT_SPINNER_Y + y);
                    uint32_t mixed = 0;
                    for (int shift = 0; shift <= 16; shift += 8) {
                        const unsigned int a = (value >> shift) & 255, b = (background >> shift) & 255;
                        mixed |= ((a * (outer - distance) + b * (distance - inner)) / (outer - inner)) << shift;
                    }
                    value = mixed;
                }
            }
            ring[y + r][x + r] = value;
        }
    }
}

static void update_drm_spinner(const struct image *image, uint8_t *base, unsigned int pitch,
                               bool reverse)
{
    uint32_t ring[BOOT_SPINNER_SIZE][BOOT_SPINNER_SIZE];
    render_spinner(image, ring);
    for (int x = 0; x < BOOT_SPINNER_SIZE; ++x) {
        const int screen_x = BOOT_SPINNER_X - BOOT_SPINNER_RADIUS + x;
        const int native_y = reverse ? screen_x : WIDTH - 1 - screen_x;
        uint32_t *row = (uint32_t *)(base + (size_t)native_y * pitch);
        for (int y = 0; y < BOOT_SPINNER_SIZE; ++y) {
            const int screen_y = BOOT_SPINNER_Y - BOOT_SPINNER_RADIUS + y;
            const int native_x = reverse ? HEIGHT - 1 - screen_y : screen_y;
            row[native_x] = ring[y][x];
        }
    }
}

static void mark(const char *path)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
    if (fd >= 0)
        close(fd);
}

static void notify_systemd(void)
{
    const char *path = getenv("NOTIFY_SOCKET");
    if (!path || strlen(path) >= sizeof(((struct sockaddr_un *)0)->sun_path))
        return;
    struct sockaddr_un address = { .sun_family = AF_UNIX };
    strcpy(address.sun_path, path);
    if (path[0] == '@')
        address.sun_path[0] = '\0';
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd >= 0) {
        sendto(fd, "READY=1", 7, MSG_NOSIGNAL, (const struct sockaddr *)&address,
               offsetof(struct sockaddr_un, sun_path) + strlen(path) + (path[0] != '@'));
        close(fd);
    }
}

static int find_dsi(int fd, uint32_t *output, uint32_t *crtc, drmModeModeInfo *mode)
{
    drmModeRes *resources = drmModeGetResources(fd);
    if (!resources)
        return -1;
    for (int i = 0; i < resources->count_connectors && !*crtc; ++i) {
        drmModeConnector *connector = drmModeGetConnector(fd, resources->connectors[i]);
        if (!connector)
            continue;
        if (connector->connector_type == DRM_MODE_CONNECTOR_DSI &&
            connector->connection == DRM_MODE_CONNECTED) {
            for (int j = 0; j < connector->count_modes && !*crtc; ++j) {
                if (connector->modes[j].hdisplay != HEIGHT || connector->modes[j].vdisplay != WIDTH)
                    continue;
                for (int k = 0; k < connector->count_encoders && !*crtc; ++k) {
                    drmModeEncoder *encoder = drmModeGetEncoder(fd, connector->encoders[k]);
                    if (!encoder)
                        continue;
                    for (int l = 0; l < resources->count_crtcs; ++l)
                        if (encoder->possible_crtcs & (1U << l)) {
                            *crtc = resources->crtcs[l];
                            *output = connector->connector_id;
                            *mode = connector->modes[j];
                            break;
                        }
                    drmModeFreeEncoder(encoder);
                }
            }
        }
        drmModeFreeConnector(connector);
    }
    drmModeFreeResources(resources);
    return *crtc ? 0 : -1;
}

static int draw_drm(const char *device, const struct image *image)
{
    const bool reverse = saved_reverse();
    uint32_t connector = 0, crtc = 0, fb = 0;
    drmModeModeInfo mode;
    int fd = -1, result = 1;
    uint8_t *base = MAP_FAILED;
    for (int attempt = 0; attempt < 65; ++attempt) {
        fd = open(device, O_RDWR | O_CLOEXEC);
        if (fd >= 0) {
            if (!find_dsi(fd, &connector, &crtc, &mode))
                break;
            close(fd);
            fd = -1;
        }
        usleep(100000);
    }
    if (fd < 0) {
        fprintf(stderr, "MIPI connector unavailable\n");
        return result;
    }
    struct drm_mode_create_dumb allocation = { .width = HEIGHT, .height = WIDTH, .bpp = 32 };
    if (drmIoctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &allocation) ||
        drmModeAddFB(fd, HEIGHT, WIDTH, 24, 32, allocation.pitch, allocation.handle, &fb))
        goto out;
    struct drm_mode_map_dumb mapping = { .handle = allocation.handle };
    if (drmIoctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &mapping))
        goto out;
    base = mmap(NULL, allocation.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, mapping.offset);
    if (base == MAP_FAILED)
        goto out;
    for (unsigned int y = 0; y < WIDTH; ++y) {
        uint32_t *row = (uint32_t *)(base + y * allocation.pitch);
        for (unsigned int x = 0; x < HEIGHT; ++x)
            row[x] = reverse ? pixel(image, y, HEIGHT - 1 - x) : pixel(image, WIDTH - 1 - y, x);
    }
    /* A complete panel reset with the dwell that recovered the physical screen. */
    if (drmModeSetCrtc(fd, crtc, 0, 0, 0, NULL, 0, NULL))
        goto out;
    sleep(2);
    update_drm_spinner(image, base, allocation.pitch, reverse);
    if (drmModeSetCrtc(fd, crtc, fb, 0, 0, &connector, 1, &mode) || drmDropMaster(fd))
        goto out;
    mark(RUNTIME "kms-ready");
    puts("boot_splash_kms_visible");
    printf("boot_splash_kms_rotation=%d\n", reverse ? 180 : 0);
    fflush(stdout);
    notify_systemd();
    /* Keep the existing mapped scanout until X11 presents the replacement.
       Updating these pixels requires no modeset or DRM master privileges. */
    int animated = 0;
    while (access(RUNTIME "x11-ready", F_OK)) {
        usleep(BOOT_SPINNER_FRAME_MS * 1000);
        update_drm_spinner(image, base, allocation.pitch, reverse);
        if (!animated) {
            puts("boot_splash_kms_spinner_active");
            fflush(stdout);
            animated = 1;
        }
    }
    result = 0;
out:
    if (result)
        perror("MIPI DRM splash");
    if (base != MAP_FAILED)
        munmap(base, allocation.size);
    close(fd);
    return result;
}

static int draw_x11(const struct image *image)
{
    Display *display = XOpenDisplay(NULL);
    if (!display)
        return 1;
    int screen = DefaultScreen(display);
    Visual *visual = DefaultVisual(display, screen);
    int depth = DefaultDepth(display, screen);
    Window root = RootWindow(display, screen);
    XSetWindowAttributes attributes = { .override_redirect = True };
    if (visual->red_mask != 0xff0000 || visual->green_mask != 0xff00 || visual->blue_mask != 0xff) {
        XCloseDisplay(display);
        return 1;
    }
    Window window = XCreateWindow(display, root, 0, 0, WIDTH, HEIGHT, 0, depth, InputOutput,
                                  visual, CWOverrideRedirect, &attributes);
    XStoreName(display, window, "DigiBack Carrier Boot");
    XImage *frame = XCreateImage(display, visual, depth, ZPixmap, 0, NULL, WIDTH, HEIGHT, 32, 0);
    if (!frame || !(frame->data = calloc(frame->bytes_per_line, HEIGHT))) {
        if (frame)
            XDestroyImage(frame);
        XCloseDisplay(display);
        return 1;
    }
    for (unsigned int y = 0; y < HEIGHT; ++y)
        for (unsigned int x = 0; x < WIDTH; ++x)
            XPutPixel(frame, x, y, pixel(image, x, y));

    Pixmap canvas = XCreatePixmap(display, window, WIDTH, HEIGHT, depth);
    GC gc = DefaultGC(display, screen);
    XPutImage(display, canvas, gc, frame, 0, 0, 0, 0, WIDTH, HEIGHT);
    XDestroyImage(frame);
    XImage *spinner = XCreateImage(display, visual, depth, ZPixmap, 0, NULL,
                                  BOOT_SPINNER_SIZE, BOOT_SPINNER_SIZE, 32, 0);
    if (!spinner || !(spinner->data = calloc(spinner->bytes_per_line, BOOT_SPINNER_SIZE))) {
        if (spinner)
            XDestroyImage(spinner);
        XCloseDisplay(display);
        return 1;
    }
    const int left = BOOT_SPINNER_X - BOOT_SPINNER_RADIUS;
    const int top = BOOT_SPINNER_Y - BOOT_SPINNER_RADIUS;
    for (int i = 0; i == 0 || (i * BOOT_SPINNER_FRAME_MS < 45000 && access(RUNTIME "home-ready", F_OK)); ++i) {
        uint32_t ring[BOOT_SPINNER_SIZE][BOOT_SPINNER_SIZE];
        render_spinner(image, ring);
        for (int y = 0; y < BOOT_SPINNER_SIZE; ++y)
            for (int x = 0; x < BOOT_SPINNER_SIZE; ++x)
                XPutPixel(spinner, x, y, ring[y][x]);
        XPutImage(display, canvas, gc, spinner, 0, 0, left, top, BOOT_SPINNER_SIZE, BOOT_SPINNER_SIZE);
        if (i == 0) {
            XSetWindowBackgroundPixmap(display, window, canvas);
            XMapRaised(display, window);
            XSync(display, False);
            mark(RUNTIME "x11-ready");
            puts("boot_splash_x11_visible");
            fflush(stdout);
        } else {
            XRaiseWindow(display, window);
            XCopyArea(display, canvas, window, gc, left, top, BOOT_SPINNER_SIZE, BOOT_SPINNER_SIZE, left, top);
            XFlush(display);
        }
        usleep(BOOT_SPINNER_FRAME_MS * 1000);
    }
    XDestroyImage(spinner);
    XDestroyWindow(display, window);
    XFreePixmap(display, canvas);
    XSync(display, False);
    mark(RUNTIME "x11-released");
    XCloseDisplay(display);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc != 4 || (strcmp(argv[1], "--drm") && strcmp(argv[1], "--x11"))) {
        fprintf(stderr, "usage: %s --drm|--x11 DEVICE IMAGE\n", argv[0]);
        return 2;
    }
    struct image image = read_image(argv[3]);
    if (!image.pixels) {
        fprintf(stderr, "Cannot decode boot splash: %s\n", argv[3]);
        return 1;
    }
    int result = !strcmp(argv[1], "--drm") ? draw_drm(argv[2], &image) : draw_x11(&image);
    free(image.pixels);
    return result;
}
