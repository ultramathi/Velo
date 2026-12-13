/*
 * velo_lifecycle.h — Explicit State Machine for Surface, Swapchain & Latched Commands
 */
#ifndef VELO_LIFECYCLE_H
#define VELO_LIFECYCLE_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

typedef enum {
    VELO_SURF_NONE = 0,
    VELO_SURF_PENDING,
    VELO_SURF_READY,
    VELO_SURF_LOST
} VeloSurfaceState;

enum {
    VELO_CMD_START_BENCH = 1u << 0,
    VELO_CMD_TAP         = 1u << 1
};

typedef struct {
    VeloSurfaceState surf_state;
    bool gfx_ready;
    void *active_win;
    int active_w;
    int active_h;
    void *pending_win;
    int pending_w;
    int pending_h;
    uint32_t pending_cmds;
} VeloLifecycle;

typedef struct {
    bool destroy_swapchain;
    bool destroy_surface;
    void *release_win;
    bool init_gfx;
    bool create_surface;
    bool create_swapchain;
    uint32_t consume_cmds;
} VeloLifecycleActions;

static inline void velo_lc_init(VeloLifecycle *lc) {
    memset(lc, 0, sizeof(*lc));
    lc->surf_state = VELO_SURF_NONE;
}

static inline void *velo_lc_on_set_surface(VeloLifecycle *lc, void *win, int w, int h) {
    void *superseded = lc->pending_win;
    lc->pending_win = win;
    lc->pending_w = w;
    lc->pending_h = h;
    if (win) {
        if (lc->surf_state != VELO_SURF_LOST) {
            lc->surf_state = VELO_SURF_PENDING;
        }
    }
    return superseded;
}

static inline void *velo_lc_on_clear_surface(VeloLifecycle *lc) {
    void *dropped_pending = lc->pending_win;
    lc->pending_win = NULL;
    lc->pending_w = 0;
    lc->pending_h = 0;
    if (lc->active_win) {
        lc->surf_state = VELO_SURF_LOST;
    } else {
        lc->surf_state = VELO_SURF_NONE;
    }
    return dropped_pending;
}

static inline void velo_lc_post_cmd(VeloLifecycle *lc, uint32_t cmd_mask) {
    lc->pending_cmds |= cmd_mask;
}

static inline void velo_lc_step(VeloLifecycle *lc, VeloLifecycleActions *act) {
    memset(act, 0, sizeof(*act));
    switch (lc->surf_state) {
        case VELO_SURF_NONE:
            if (lc->pending_win) {
                lc->surf_state = VELO_SURF_PENDING;
                velo_lc_step(lc, act);
            }
            return;

        case VELO_SURF_LOST:
            act->destroy_swapchain = true;
            act->destroy_surface = true;
            act->release_win = lc->active_win;
            lc->active_win = NULL;
            lc->active_w = 0;
            lc->active_h = 0;
            lc->surf_state = lc->pending_win ? VELO_SURF_PENDING : VELO_SURF_NONE;
            return;

        case VELO_SURF_PENDING:
            if (!lc->pending_win) {
                lc->surf_state = lc->active_win ? VELO_SURF_READY : VELO_SURF_NONE;
                break;
            }
            if (lc->active_win == lc->pending_win &&
                lc->active_w == lc->pending_w &&
                lc->active_h == lc->pending_h) {
                act->release_win = lc->pending_win;
                lc->pending_win = NULL;
                lc->surf_state = VELO_SURF_READY;
                break;
            }
            if (lc->active_win) {
                act->destroy_swapchain = true;
                act->destroy_surface = true;
                act->release_win = lc->active_win;
            }
            lc->active_win = lc->pending_win;
            lc->active_w = lc->pending_w;
            lc->active_h = lc->pending_h;
            lc->pending_win = NULL;
            if (!lc->gfx_ready) {
                act->init_gfx = true;
                lc->gfx_ready = true;
            } else {
                act->create_surface = true;
            }
            act->create_swapchain = true;
            lc->surf_state = VELO_SURF_READY;
            break;

        case VELO_SURF_READY:
            break;
    }

    if (lc->surf_state == VELO_SURF_READY && lc->pending_cmds != 0u) {
        act->consume_cmds = lc->pending_cmds;
        lc->pending_cmds = 0u;
    }
}

#endif /* VELO_LIFECYCLE_H */
