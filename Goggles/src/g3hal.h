/*
 * Minimal declarations for DJI's display HAL on the Goggles 3 (64-bit, fw v01.00.1600).
 *
 * Derived by disassembling /system/bin/test_disp, libduml_fb.so and libduml_hal.so on the
 * device, cross-checked against the reverse-engineered names in fpv-wtf/msp-osd
 * (jni/hw/duml_hal.h, written for the older 32-bit FPV goggles). Only what g3view needs.
 */
#pragma once
#include <stdint.h>

typedef int32_t duss_result_t;
typedef struct duss_hal_obj *duss_hal_obj_handle_t;
typedef struct duss_hal_mem_buf *duss_hal_mem_handle_t;

/* One row of the table passed to duss_hal_initialize; terminated by an all-zero row.
 * test_disp uses exactly these two rows. 32 bytes each on arm64. */
typedef struct {
    const char *name;
    duss_result_t (*attach)(char *, duss_hal_obj_handle_t *);
    duss_result_t (*detach)(duss_hal_obj_handle_t);
    duss_hal_obj_handle_t obj;
} duss_hal_device_desc_t;

/* Opaque: duss_hal_display_open hands back a pointer to one of these. */
typedef struct duss_disp_instance duss_disp_instance_handle_t;

/* 24 bytes: libduml_hal.so's ioctl_disp_plane_blending_set reads up to +0x17 (firmware 01.00.1600). Taken for 20 until
 * 0.3.18: voffset then came from the stack behind it, and once put the whole picture 1.5 billion rows down. */
typedef struct __attribute__((packed)) {
    uint8_t is_enable;      /* +0x00 */
    uint8_t glb_alpha_en;   /* +0x01 */
    uint8_t pad2, pad3;
    int32_t glb_alpha_val;  /* +0x04 */
    uint8_t blending_alg;   /* +0x08 */
    int8_t  order;          /* +0x09 */
    uint8_t pada, padb;
    int32_t padc;           /* +0x0c: passed on, meaning not known; 0 */
    int32_t hoffset;        /* +0x10 */
    int32_t voffset;        /* +0x14 */
} duss_disp_plane_blending_t;
_Static_assert(sizeof(duss_disp_plane_blending_t) == 24, "DJI reads 24 bytes");

/* test_disp's frame buffer: calloc(0x330); fb_mem_alloc_with_info fills it.
 * The duss_hal_mem_handle_t for the ION buffer lives at +0x20. */
#define G3_FB_STRUCT_SIZE 0x330
#define G3_FB_MEM_HANDLE(fb) (*(duss_hal_mem_handle_t *)((uint8_t *)(fb) + 0x20))

/* DJI pixel format test_disp maps its "6" (RGBA8888 slot) to; bytes in memory are B,G,R,A. */
#define G3_PIXFMT_BGRA 20015

duss_result_t duss_hal_initialize(duss_hal_device_desc_t *table);
duss_result_t duss_hal_deinitialize(void);
duss_result_t duss_hal_attach_disp(char *, duss_hal_obj_handle_t *);
duss_result_t duss_hal_detach_disp(duss_hal_obj_handle_t);
duss_result_t duss_hal_attach_ion_mem(char *, duss_hal_obj_handle_t *);
duss_result_t duss_hal_detach_ion_mem(duss_hal_obj_handle_t);
duss_result_t duss_hal_device_open(const char *name, void *unknown, duss_hal_obj_handle_t *out);
duss_result_t duss_hal_device_close(duss_hal_obj_handle_t);

duss_result_t duss_hal_display_open(duss_hal_obj_handle_t dev, duss_disp_instance_handle_t **out, uint8_t vop_id);
duss_result_t duss_hal_display_close(duss_disp_instance_handle_t *);
/* plane_id is in/out: write the wanted plane before the call (test_disp passes type 6). */
duss_result_t duss_hal_display_aquire_plane(duss_disp_instance_handle_t *, uint8_t plane_type, int8_t *plane_id);
duss_result_t duss_hal_display_release_plane(duss_disp_instance_handle_t *, int8_t plane_id);
duss_result_t duss_hal_display_plane_blending_set(duss_disp_instance_handle_t *, int8_t plane_id, duss_disp_plane_blending_t *);
duss_result_t duss_hal_display_port_enable(duss_disp_instance_handle_t *, uint8_t port, uint8_t enable);
duss_result_t duss_hal_display_push_frame(duss_disp_instance_handle_t *, int8_t plane_id, void *fb);

duss_result_t duss_hal_mem_sync(duss_hal_mem_handle_t, uint32_t dir);

/* libduml_fb.so */
duss_result_t fb_mem_init(void);
duss_result_t fb_mem_deinit(void);
/* Returns the CPU (mapped) address of the new buffer, NULL on failure.
 * ion may be NULL: fb_mem_init's global ION object is used. */
void *fb_mem_alloc_with_info(duss_hal_obj_handle_t ion, int32_t width, int32_t height, int32_t pixfmt,
                             int32_t align, int32_t count, int32_t flags, void *fb_out);
duss_result_t fb_mem_free(void *fb);
