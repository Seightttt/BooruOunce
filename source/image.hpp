// image.hpp - image decoding and downscaling for BooruOunce.
//
// The 3DS original decoded JPEGs with libjpeg-turbo's integral scale
// factors (1/1 .. 1/8) and used stb_image only for the camera path's
// PNG/BMP inputs. The Switch 2 port decodes everything with stb_image
// (JPEG/PNG/BMP; GIF is not supported and reports a clean error) and
// downscales with a box-halving + bilinear pass of our own, so every
// format goes through one code path and the scaler is exact for any
// target size instead of snapping to 1/8 steps.
//
// All decodes are guarded: an image whose full-resolution RGBA exceeds
// IMG_MAX_PIXELS is rejected before stb allocates anything, because
// stb expands to W*H*4 up front. safebooru serves originals up to
// 10660x6000 (~64 MP, ~256 MB decoded) - that is the ceiling.

#pragma once

#include <cstdint>
#include <cstddef>

// Largest full-resolution decode we will attempt, in pixels.
#define IMG_MAX_PIXELS (64LL * 1024 * 1024)

// Decode JPEG/PNG/BMP from a memory buffer into a fresh malloc'd
// RGBA8 buffer (*out is set; caller frees with free()). Returns false
// on any failure; when err != NULL it receives a human-readable reason.
bool img_decode_rgba(const void* data, size_t size, uint32_t** out,
                     int* w, int* h, char* err, int errsz);

// Decode the file at path the same way (stb reads it itself, so the
// compressed bytes never have to be resident).
bool img_decode_file(const char* path, uint32_t** out, int* w, int* h,
                     char* err, int errsz);

// Aspect-fit dims: largest dw x dh inside maxw x maxh keeping the
// source ratio. Always returns at least 1x1 when sw/sh/maxw/maxh > 0.
void img_fit_dims(int sw, int sh, int maxw, int maxh, int* dw, int* dh);

// Downscale (or upscale) src -> dst, both RGBA8. Box-halving while the
// source is much larger than the target (cheap and aliasing-free),
// then one bilinear pass to the exact target size. dst must have room
// for dw*dh pixels; dims may exceed src (bilinear upscale).
void img_scale_down(const uint32_t* src, int sw, int sh,
                    uint32_t* dst, int dw, int dh);

// Decode the file at path, scale to fit maxw x maxh and centre it on a
// fresh malloc'd maxw x maxh RGBA8 canvas filled with bg (the album
// letterbox). *iw/*ih report the scaled image's own dims inside the
// canvas. Returns the canvas or NULL with *err set; caller frees.
uint32_t* img_decode_file_letterbox(const char* path, int maxw, int maxh,
                                    uint32_t bg, int* iw, int* ih,
                                    char* err, int errsz);
