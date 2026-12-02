/* The kernel and library calls of the recovery UI, with no decisions of
 * their own: the DRM requests whose structures carry pointers, the dumb
 * buffers wrapped in Cairo surfaces, the loginui drawing calls, and the
 * memory that holds a typed secret.
 *
 * It speaks the DRM interface itself, so it needs no libdrm. Which card,
 * output, mode and CRTC to use is chosen by the Foundation code. */

#define _GNU_SOURCE

#include <cairo/cairo.h>
#include <drm/drm.h>
#include <drm/drm_mode.h>
#include <errno.h>
#include <fcntl.h>
#include <loginui.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include "foundation/library.h"

enum { RECOVERY_RETRIES = 4 };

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
    uint32_t *connectors;
    uint32_t *crtcs;
    uint32_t connector_count;
    uint32_t crtc_count;
} recovery_resources_list;

typedef struct {
    uint32_t id;
    uint32_t encoder;
    uint32_t connection;
    uint32_t mode_count;
    struct drm_mode_modeinfo *modes;
} recovery_output;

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

/* Reads one connector: whether it is connected, its encoder and its
 * modes, asking again while their number changes between the two calls.
 * Returns NULL when the connector cannot be read. */
void *recovery_drm_output(int32_t fd, uint32_t id) {
    int attempt;
    for (attempt = 0; attempt < RECOVERY_RETRIES; ++attempt) {
        struct drm_mode_get_connector counted = {.connector_id = id};
        struct drm_mode_get_connector listed;
        recovery_output *output;
        uint32_t *properties;
        uint64_t *values;
        uint32_t *encoders;
        if (recovery_ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &counted) != 0) {
            return NULL;
        }
        listed = counted;
        output = calloc(1, sizeof(*output));
        properties = calloc(counted.count_props + 1, sizeof(uint32_t));
        values = calloc(counted.count_props + 1, sizeof(uint64_t));
        encoders = calloc(counted.count_encoders + 1, sizeof(uint32_t));
        if (output != NULL) {
            output->modes = calloc(counted.count_modes + 1, sizeof(*output->modes));
        }
        if (output == NULL || output->modes == NULL || properties == NULL || values == NULL ||
            encoders == NULL) {
            if (output != NULL) {
                free(output->modes);
            }
            free(output);
            free(properties);
            free(values);
            free(encoders);
            return NULL;
        }
        listed.modes_ptr = (uintptr_t)output->modes;
        listed.props_ptr = (uintptr_t)properties;
        listed.prop_values_ptr = (uintptr_t)values;
        listed.encoders_ptr = (uintptr_t)encoders;
        const int read = recovery_ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &listed);
        free(properties);
        free(values);
        free(encoders);
        if (read == 0 && listed.count_modes <= counted.count_modes &&
            listed.count_props <= counted.count_props &&
            listed.count_encoders <= counted.count_encoders) {
            output->id = listed.connector_id;
            output->encoder = listed.encoder_id;
            output->connection = listed.connection;
            output->mode_count = listed.count_modes;
            return output;
        }
        free(output->modes);
        free(output);
        if (read != 0) {
            return NULL;
        }
    }
    return NULL;
}

/* Tells whether the connector has a display attached. */
bool recovery_drm_output_connected(void *output) {
    return ((recovery_output *)output)->connection == 1;
}

int32_t recovery_drm_output_modes(void *output) {
    return (int32_t)((recovery_output *)output)->mode_count;
}

uint32_t recovery_drm_output_encoder(void *output) {
    return ((recovery_output *)output)->encoder;
}

uint32_t recovery_drm_output_id(void *output) {
    return ((recovery_output *)output)->id;
}

void recovery_drm_output_free(void *output) {
    recovery_output *read = output;
    if (read != NULL) {
        free(read->modes);
        free(read);
    }
}

/* Returns the CRTC an encoder drives, or 0 when it cannot be read. */
uint32_t recovery_drm_encoder_crtc(int32_t fd, uint32_t id) {
    struct drm_mode_get_encoder encoder = {.encoder_id = id};
    if (recovery_ioctl(fd, DRM_IOCTL_MODE_GETENCODER, &encoder) != 0) {
        return 0;
    }
    return encoder.crtc_id;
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

/* Reads the connectors and CRTCs of a card. Returns NULL when it cannot. */
void *recovery_drm_resources(int32_t fd) {
    recovery_resources_list *list = calloc(1, sizeof(*list));
    if (list == NULL) {
        return NULL;
    }
    if (!recovery_resources(fd, &list->connectors, &list->connector_count, &list->crtcs,
                            &list->crtc_count)) {
        free(list);
        return NULL;
    }
    return list;
}

int32_t recovery_drm_connector_count(void *resources) {
    return (int32_t)((recovery_resources_list *)resources)->connector_count;
}

/* Returns connector `index`, or 0 outside the list. */
uint32_t recovery_drm_connector_at(void *resources, int32_t index) {
    const recovery_resources_list *list = resources;
    if (index < 0 || (uint32_t)index >= list->connector_count) {
        return 0;
    }
    return list->connectors[index];
}

int32_t recovery_drm_crtc_count(void *resources) {
    return (int32_t)((recovery_resources_list *)resources)->crtc_count;
}

/* Returns CRTC `index`, or 0 outside the list. */
uint32_t recovery_drm_crtc_at(void *resources, int32_t index) {
    const recovery_resources_list *list = resources;
    if (index < 0 || (uint32_t)index >= list->crtc_count) {
        return 0;
    }
    return list->crtcs[index];
}

void recovery_drm_resources_free(void *resources) {
    recovery_resources_list *list = resources;
    if (list != NULL) {
        free(list->connectors);
        free(list->crtcs);
        free(list);
    }
}

/* Prepares two buffers of mode `mode` of an output and shows them through
 * a CRTC. The display takes the descriptor and closes it when it cannot be
 * prepared. Returns NULL then. */
void *recovery_display_create(int32_t fd, uint32_t crtc, void *output, int32_t mode) {
    const recovery_output *chosen = output;
    recovery_display *display;
    if (chosen == NULL || mode < 0 || (uint32_t)mode >= chosen->mode_count) {
        close(fd);
        return NULL;
    }
    display = calloc(1, sizeof(*display));
    if (display == NULL) {
        close(fd);
        return NULL;
    }
    display->fd = fd;
    display->crtc = crtc;
    display->connector = chosen->id;
    display->mode = chosen->modes[mode];
    if (!recovery_buffer_create(fd, &display->buffers[0], display->mode.hdisplay,
                                display->mode.vdisplay) ||
        !recovery_buffer_create(fd, &display->buffers[1], display->mode.hdisplay,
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

typedef struct {
    char *bytes;
    int32_t capacity;
} recovery_secret;

/* Opens memory for a typed secret of at most capacity bytes, all zero. */
void *recovery_secret_open(int32_t capacity) {
    recovery_secret *secret;
    if (capacity < 0) {
        return NULL;
    }
    secret = calloc(1, sizeof(*secret));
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

/* Stores one byte at `index`; false outside the memory. */
bool recovery_secret_store(void *memory, int32_t index, int32_t value) {
    recovery_secret *secret = memory;
    if (secret == NULL || index < 0 || index >= secret->capacity) {
        return false;
    }
    secret->bytes[index] = (char)value;
    return true;
}

/* Zeroes the bytes from `index` to the end in a way the compiler keeps. */
void recovery_secret_wipe(void *memory, int32_t index) {
    recovery_secret *secret = memory;
    if (secret == NULL || index < 0 || index > secret->capacity) {
        return;
    }
    explicit_bzero(secret->bytes + index, (size_t)(secret->capacity - index) + 1);
}

/* Copies the first `length` bytes out as a text. Only printable ASCII is
 * ever stored, so the copy is valid UTF-8. */
fdn_string recovery_secret_text(void *memory, int32_t length) {
    const recovery_secret *secret = memory;
    fdn_string result = {0};
    size_t size = 0;
    char *copy;
    if (secret != NULL && length > 0) {
        size = (size_t)(length < secret->capacity ? length : secret->capacity);
    }
    copy = fdn_alloc(size + 1);
    if (copy == NULL) {
        return result;
    }
    if (size > 0) {
        memcpy(copy, secret->bytes, size);
    }
    copy[size] = 0;
    result.data = copy;
    result.length = size;
    result.owned = 1;
    return result;
}
