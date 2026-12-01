/* The screen, the keyboard and the drawing calls of the recovery UI.
 *
 * The display takes a DRM output directly, with no compositor: two dumb
 * buffers, each wrapped in a Cairo surface, shown in turn with SETCRTC. It
 * speaks the kernel interface itself, so it needs no libdrm. Text and
 * rounded shapes are drawn by the shared loginui renderer, as on the
 * greeter and the boot splash. */

#define _GNU_SOURCE

#include <cairo/cairo.h>
#include <drm/drm.h>
#include <drm/drm_mode.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <loginui.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include "foundation/library.h"

enum { RECOVERY_INPUTS = 16, RECOVERY_INPUT_NODES = 32, RECOVERY_RETRIES = 4 };

typedef struct {
    uint32_t id;
    uint32_t handle;
    uint32_t pitch;
    uint64_t size;
    void *pixels;
    cairo_surface_t *surface;
} recovery_buffer;

typedef struct {
    int fd;
    uint32_t crtc;
    uint32_t connector;
    struct drm_mode_modeinfo mode;
    recovery_buffer buffers[2];
} recovery_display;

typedef struct {
    int fds[RECOVERY_INPUTS];
    short ready[RECOVERY_INPUTS];
    int count;
} recovery_input;

static char *recovery_text_of(const fdn_string *value) {
    char *out = malloc(value->length + 1);
    if (out == NULL) {
        return NULL;
    }
    memcpy(out, value->data, value->length);
    out[value->length] = 0;
    return out;
}

static int recovery_ioctl(int fd, unsigned long request, void *argument) {
    int result;
    do {
        result = ioctl(fd, request, argument);
    } while (result == -1 && (errno == EINTR || errno == EAGAIN));
    return result;
}

/* Reads the connectors and CRTCs of the card, asking again while their
 * number changes between the two calls. */
static bool recovery_resources(int fd, uint32_t **connectors, uint32_t *connector_count,
                               uint32_t **crtcs, uint32_t *crtc_count) {
    int attempt;
    for (attempt = 0; attempt < RECOVERY_RETRIES; ++attempt) {
        struct drm_mode_card_res counted = {0};
        struct drm_mode_card_res listed = {0};
        uint32_t *fbs;
        uint32_t *encoders;
        if (recovery_ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &counted) != 0) {
            return false;
        }
        listed = counted;
        fbs = calloc(counted.count_fbs + 1, sizeof(uint32_t));
        encoders = calloc(counted.count_encoders + 1, sizeof(uint32_t));
        *connectors = calloc(counted.count_connectors + 1, sizeof(uint32_t));
        *crtcs = calloc(counted.count_crtcs + 1, sizeof(uint32_t));
        if (fbs == NULL || encoders == NULL || *connectors == NULL || *crtcs == NULL) {
            free(fbs);
            free(encoders);
            free(*connectors);
            free(*crtcs);
            return false;
        }
        listed.fb_id_ptr = (uintptr_t)fbs;
        listed.encoder_id_ptr = (uintptr_t)encoders;
        listed.connector_id_ptr = (uintptr_t)*connectors;
        listed.crtc_id_ptr = (uintptr_t)*crtcs;
        const int read = recovery_ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &listed);
        free(fbs);
        free(encoders);
        if (read == 0 && listed.count_fbs <= counted.count_fbs &&
            listed.count_encoders <= counted.count_encoders &&
            listed.count_connectors <= counted.count_connectors &&
            listed.count_crtcs <= counted.count_crtcs) {
            *connector_count = listed.count_connectors;
            *crtc_count = listed.count_crtcs;
            return true;
        }
        free(*connectors);
        free(*crtcs);
        if (read != 0) {
            return false;
        }
    }
    return false;
}

/* Probes one connector. When it is connected and has modes, keeps its
 * first mode and the CRTC its encoder drives. */
static bool recovery_connector(recovery_display *display, uint32_t id) {
    int attempt;
    for (attempt = 0; attempt < RECOVERY_RETRIES; ++attempt) {
        struct drm_mode_get_connector counted = {.connector_id = id};
        struct drm_mode_get_connector listed;
        struct drm_mode_modeinfo *modes;
        uint32_t *properties;
        uint64_t *values;
        uint32_t *encoders;
        if (recovery_ioctl(display->fd, DRM_IOCTL_MODE_GETCONNECTOR, &counted) != 0) {
            return false;
        }
        listed = counted;
        modes = calloc(counted.count_modes + 1, sizeof(*modes));
        properties = calloc(counted.count_props + 1, sizeof(uint32_t));
        values = calloc(counted.count_props + 1, sizeof(uint64_t));
        encoders = calloc(counted.count_encoders + 1, sizeof(uint32_t));
        if (modes == NULL || properties == NULL || values == NULL || encoders == NULL) {
            free(modes);
            free(properties);
            free(values);
            free(encoders);
            return false;
        }
        listed.modes_ptr = (uintptr_t)modes;
        listed.props_ptr = (uintptr_t)properties;
        listed.prop_values_ptr = (uintptr_t)values;
        listed.encoders_ptr = (uintptr_t)encoders;
        const int read = recovery_ioctl(display->fd, DRM_IOCTL_MODE_GETCONNECTOR, &listed);
        const bool complete = read == 0 && listed.count_modes <= counted.count_modes &&
                              listed.count_props <= counted.count_props &&
                              listed.count_encoders <= counted.count_encoders;
        bool chosen = false;
        if (complete && listed.connection == 1 && listed.count_modes > 0) {
            display->connector = listed.connector_id;
            display->mode = modes[0];
            chosen = true;
        }
        free(modes);
        free(properties);
        free(values);
        free(encoders);
        if (read != 0) {
            return false;
        }
        if (!complete) {
            continue;
        }
        if (chosen && listed.encoder_id != 0) {
            struct drm_mode_get_encoder encoder = {.encoder_id = listed.encoder_id};
            if (recovery_ioctl(display->fd, DRM_IOCTL_MODE_GETENCODER, &encoder) == 0) {
                display->crtc = encoder.crtc_id;
            }
        }
        return chosen;
    }
    return false;
}

static bool recovery_buffer_create(int fd, recovery_buffer *buffer, uint32_t width,
                                   uint32_t height) {
    struct drm_mode_create_dumb created = {.width = width, .height = height, .bpp = 32};
    struct drm_mode_fb_cmd framebuffer = {0};
    struct drm_mode_map_dumb mapped = {0};
    if (recovery_ioctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &created) != 0) {
        return false;
    }
    buffer->handle = created.handle;
    buffer->pitch = created.pitch;
    buffer->size = created.size;
    framebuffer.width = width;
    framebuffer.height = height;
    framebuffer.pitch = created.pitch;
    framebuffer.bpp = 32;
    framebuffer.depth = 24;
    framebuffer.handle = created.handle;
    if (recovery_ioctl(fd, DRM_IOCTL_MODE_ADDFB, &framebuffer) != 0) {
        return false;
    }
    buffer->id = framebuffer.fb_id;
    mapped.handle = created.handle;
    if (recovery_ioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &mapped) != 0) {
        return false;
    }
    buffer->pixels = mmap(NULL, created.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd,
                          (off_t)mapped.offset);
    if (buffer->pixels == MAP_FAILED) {
        buffer->pixels = NULL;
        return false;
    }
    buffer->surface = cairo_image_surface_create_for_data(
        buffer->pixels, CAIRO_FORMAT_RGB24, (int)width, (int)height, (int)created.pitch);
    return true;
}

static void recovery_display_free(recovery_display *display) {
    int index;
    for (index = 0; index < 2; ++index) {
        recovery_buffer *buffer = &display->buffers[index];
        if (buffer->surface != NULL) {
            cairo_surface_destroy(buffer->surface);
        }
        if (buffer->pixels != NULL) {
            munmap(buffer->pixels, buffer->size);
        }
    }
    if (display->fd >= 0) {
        close(display->fd);
    }
    free(display);
}

/* Takes the first connected output of the first card that opens and
 * prepares two buffers of its first mode. Returns NULL without one. */
void *recovery_display_open(void) {
    static const char *const cards[] = {"/dev/dri/card0", "/dev/dri/card1", "/dev/dri/card2"};
    recovery_display *display = calloc(1, sizeof(*display));
    uint32_t *connectors = NULL;
    uint32_t *crtcs = NULL;
    uint32_t connector_count = 0;
    uint32_t crtc_count = 0;
    uint32_t index;
    size_t card;
    if (display == NULL) {
        return NULL;
    }
    display->fd = -1;
    for (card = 0; card < sizeof(cards) / sizeof(cards[0]); ++card) {
        display->fd = open(cards[card], O_RDWR | O_CLOEXEC);
        if (display->fd >= 0) {
            break;
        }
    }
    if (display->fd < 0 ||
        !recovery_resources(display->fd, &connectors, &connector_count, &crtcs, &crtc_count)) {
        recovery_display_free(display);
        return NULL;
    }
    for (index = 0; index < connector_count; ++index) {
        if (recovery_connector(display, connectors[index])) {
            break;
        }
    }
    if (display->connector != 0 && display->crtc == 0 && crtc_count > 0) {
        display->crtc = crtcs[0];
    }
    free(connectors);
    free(crtcs);
    if (display->crtc == 0 || display->connector == 0 ||
        !recovery_buffer_create(display->fd, &display->buffers[0], display->mode.hdisplay,
                                display->mode.vdisplay) ||
        !recovery_buffer_create(display->fd, &display->buffers[1], display->mode.hdisplay,
                                display->mode.vdisplay)) {
        recovery_display_free(display);
        return NULL;
    }
    return display;
}

int32_t recovery_display_width(void *display) {
    return ((recovery_display *)display)->mode.hdisplay;
}

int32_t recovery_display_height(void *display) {
    return ((recovery_display *)display)->mode.vdisplay;
}

/* Starts drawing into buffer 0 or 1. */
void *recovery_display_begin(void *display, int32_t index) {
    return cairo_create(((recovery_display *)display)->buffers[index & 1].surface);
}

/* Ends the drawing started on a buffer and puts the buffer on screen. */
void recovery_display_show(void *display, void *context, int32_t index) {
    recovery_display *shown = display;
    recovery_buffer *buffer = &shown->buffers[index & 1];
    struct drm_mode_crtc crtc = {0};
    cairo_destroy(context);
    cairo_surface_flush(buffer->surface);
    crtc.set_connectors_ptr = (uintptr_t)&shown->connector;
    crtc.count_connectors = 1;
    crtc.crtc_id = shown->crtc;
    crtc.fb_id = buffer->id;
    crtc.mode_valid = 1;
    crtc.mode = shown->mode;
    (void)recovery_ioctl(shown->fd, DRM_IOCTL_MODE_SETCRTC, &crtc);
}

/* Starts drawing into an image in memory, for previews. */
void *recovery_canvas_open(int32_t width, int32_t height) {
    return cairo_create(cairo_image_surface_create(CAIRO_FORMAT_RGB24, width, height));
}

/* Writes an image started with recovery_canvas_open to a PNG file and
 * releases it. Returns the Cairo status, zero on success. */
int32_t recovery_canvas_save(void *context, const fdn_string *path) {
    cairo_surface_t *surface = cairo_surface_reference(cairo_get_target(context));
    char *name = recovery_text_of(path);
    cairo_status_t status = CAIRO_STATUS_NO_MEMORY;
    cairo_destroy(context);
    if (name != NULL) {
        status = cairo_surface_write_to_png(surface, name);
    }
    free(name);
    cairo_surface_destroy(surface);
    return (int32_t)status;
}

void recovery_paint(void *context, double red, double green, double blue) {
    cairo_set_source_rgb(context, red, green, blue);
    cairo_paint(context);
}

void recovery_fill(void *context, double x, double y, double width, double height,
                   double radius, double red, double green, double blue, double alpha) {
    loginui_rounded_rect(context, x, y, width, height, radius);
    cairo_set_source_rgba(context, red, green, blue, alpha);
    cairo_fill(context);
}

void recovery_outline(void *context, double x, double y, double width, double height,
                      double radius, double red, double green, double blue, double alpha,
                      double line) {
    loginui_rounded_rect(context, x, y, width, height, radius);
    cairo_set_source_rgba(context, red, green, blue, alpha);
    cairo_set_line_width(context, line);
    cairo_stroke(context);
}

/* Draws a text with its top at y; align 0 is left of x, 1 centred on x,
 * 2 right of x. */
void recovery_text(void *context, const fdn_string *font, const fdn_string *value, double x,
                   double y, int32_t align, double red, double green, double blue) {
    char *face = recovery_text_of(font);
    char *shown = recovery_text_of(value);
    if (face != NULL && shown != NULL) {
        loginui_text(context, face, shown, x, y, align, red, green, blue);
    }
    free(face);
    free(shown);
}

int32_t recovery_text_height(void *context, const fdn_string *font, const fdn_string *value) {
    char *face = recovery_text_of(font);
    char *shown = recovery_text_of(value);
    int width = 0;
    int height = 0;
    if (face != NULL && shown != NULL) {
        loginui_text_size(context, face, shown, &width, &height);
    }
    free(face);
    free(shown);
    return height;
}

/* Opens every event device that can be read, up to sixteen. */
void *recovery_input_open(void) {
    recovery_input *input = calloc(1, sizeof(*input));
    int node;
    if (input == NULL) {
        return NULL;
    }
    for (node = 0; node < RECOVERY_INPUT_NODES && input->count < RECOVERY_INPUTS; ++node) {
        char path[64];
        int fd;
        snprintf(path, sizeof(path), "/dev/input/event%d", node);
        fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) {
            continue;
        }
        input->fds[input->count] = fd;
        input->count += 1;
    }
    return input;
}

/* Waits up to timeout milliseconds for any device to have events and
 * returns the number that have them. */
int32_t recovery_input_wait(void *input, int32_t timeout) {
    recovery_input *devices = input;
    struct pollfd waited[RECOVERY_INPUTS];
    int count;
    int index;
    int result;
    if (devices == NULL || devices->count <= 0 || devices->count > RECOVERY_INPUTS) {
        return 0;
    }
    count = devices->count;
    for (index = 0; index < count; ++index) {
        waited[index].fd = devices->fds[index];
        waited[index].events = POLLIN;
        waited[index].revents = 0;
    }
    result = poll(waited, (nfds_t)count, timeout);
    for (index = 0; index < count; ++index) {
        devices->ready[index] = result > 0 ? waited[index].revents : 0;
    }
    return result;
}

int32_t recovery_input_count(void *input) {
    return input == NULL ? 0 : ((recovery_input *)input)->count;
}

bool recovery_input_ready(void *input, int32_t index) {
    const recovery_input *devices = input;
    if (devices == NULL || index < 0 || index >= devices->count) {
        return false;
    }
    return (devices->ready[index] & POLLIN) != 0;
}

/* Reads the next event of a device; false when it has none. */
bool recovery_input_read(void *input, int32_t index, int32_t *type, int32_t *code,
                         int32_t *value) {
    const recovery_input *devices = input;
    struct input_event event;
    if (devices == NULL || index < 0 || index >= devices->count) {
        return false;
    }
    if (read(devices->fds[index], &event, sizeof(event)) != (ssize_t)sizeof(event)) {
        return false;
    }
    *type = event.type;
    *code = event.code;
    *value = event.value;
    return true;
}

typedef struct {
    char *bytes;
    int32_t length;
    int32_t capacity;
} recovery_secret;

/* Opens a buffer for a typed secret of at most capacity bytes. Its bytes
 * are zeroed whenever it is cleared. */
void *recovery_secret_open(int32_t capacity) {
    recovery_secret *secret = calloc(1, sizeof(*secret));
    if (secret == NULL) {
        return NULL;
    }
    secret->bytes = calloc((size_t)capacity + 1, 1);
    if (secret->bytes == NULL) {
        free(secret);
        return NULL;
    }
    secret->capacity = capacity;
    return secret;
}

bool recovery_secret_push(void *buffer, int32_t value) {
    recovery_secret *secret = buffer;
    if (secret->length >= secret->capacity) {
        return false;
    }
    secret->bytes[secret->length] = (char)value;
    secret->length += 1;
    return true;
}

void recovery_secret_pop(void *buffer) {
    recovery_secret *secret = buffer;
    if (secret->length > 0) {
        secret->length -= 1;
        secret->bytes[secret->length] = 0;
    }
}

int32_t recovery_secret_length(void *buffer) {
    return ((recovery_secret *)buffer)->length;
}

void recovery_secret_clear(void *buffer) {
    recovery_secret *secret = buffer;
    explicit_bzero(secret->bytes, (size_t)secret->capacity + 1);
    secret->length = 0;
}

/* Copies the secret out as a text; only printable ASCII is ever typed in,
 * so the copy is valid UTF-8. */
fdn_string recovery_secret_text(void *buffer) {
    const recovery_secret *secret = buffer;
    char *copy = fdn_alloc((size_t)secret->length + 1);
    fdn_string result;
    memcpy(copy, secret->bytes, (size_t)secret->length);
    copy[secret->length] = 0;
    result.data = copy;
    result.length = (size_t)secret->length;
    result.owned = 1;
    return result;
}
