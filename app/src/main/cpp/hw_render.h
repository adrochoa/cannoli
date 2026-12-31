#pragma once
// OpenGL ES hardware rendering for libretro cores (RETRO_ENVIRONMENT_SET_HW_RENDER).
// The core draws into an offscreen framebuffer. Each new frame is copied into the
// frontend's ordinary frame texture, so scaling, shaders and overlays work unchanged.
#include <stdint.h>

void hw_reset();                              // forget everything (new core)
bool hw_set_callback(void *retro_callback);   // env 14, false if unsupported
bool hw_active();
void hw_set_max_size(unsigned w, unsigned h);
void hw_prepare();                            // GL thread, before retro_run
bool hw_ready();
void hw_present(unsigned texture, unsigned w, unsigned h, bool new_frame); // GL thread
void hw_make_current();                       // before core calls made while paused
void hw_release_current();
void hw_read_frame(void *dst, unsigned w, unsigned h); // RGBA, top row first
