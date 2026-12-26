#include "frame_pool.h"
#include <stdlib.h>
#include <string.h>

bool fp_init(FramePool *p, int n, size_t bytes_each) {
    memset(p, 0, sizeof *p);
    if (n < 2 || n > 16 || bytes_each == 0) return false;
    p->f = (VFrame *)calloc((size_t)n, sizeof(VFrame));
    p->freeq = (int *)calloc((size_t)n, sizeof(int));
    p->readyq = (int *)calloc((size_t)n, sizeof(int));
    if (!p->f || !p->freeq || !p->readyq) { fp_destroy(p); return false; }
    p->n = n;
    for (int i = 0; i < n; i++) {
        p->f[i].pix = (u8 *)linearMemAlign(bytes_each, 0x80);
        if (!p->f[i].pix) { fp_destroy(p); return false; }
        memset(p->f[i].pix, 0, bytes_each);
        p->f[i].bytes = bytes_each;
        p->f[i].idx = i;
        p->freeq[i] = i;
    }
    p->fc = n;
    LightLock_Init(&p->lock);
    return true;
}

void fp_destroy(FramePool *p) {
    if (p->f) {
        for (int i = 0; i < p->n; i++) if (p->f[i].pix) linearFree(p->f[i].pix);
    }
    free(p->f); free(p->freeq); free(p->readyq);
    memset(p, 0, sizeof *p);
}

VFrame *fp_acquire_free(FramePool *p) {
    VFrame *r = NULL;
    LightLock_Lock(&p->lock);
    if (p->fc > 0) {
        r = &p->f[p->freeq[p->fh]];
        p->fh = (p->fh + 1) % p->n;
        p->fc--;
    }
    LightLock_Unlock(&p->lock);
    return r;
}

void fp_submit_ready(FramePool *p, VFrame *f) {
    LightLock_Lock(&p->lock);
    p->readyq[(p->rh + p->rc) % p->n] = f->idx;
    p->rc++;
    LightLock_Unlock(&p->lock);
}

VFrame *fp_peek_ready(FramePool *p) {
    VFrame *r = NULL;
    LightLock_Lock(&p->lock);
    if (p->rc > 0) r = &p->f[p->readyq[p->rh]];
    LightLock_Unlock(&p->lock);
    return r;
}

VFrame *fp_pop_ready(FramePool *p) {
    VFrame *r = NULL;
    LightLock_Lock(&p->lock);
    if (p->rc > 0) {
        r = &p->f[p->readyq[p->rh]];
        p->rh = (p->rh + 1) % p->n;
        p->rc--;
    }
    LightLock_Unlock(&p->lock);
    return r;
}

void fp_release(FramePool *p, VFrame *f) {
    LightLock_Lock(&p->lock);
    p->freeq[(p->fh + p->fc) % p->n] = f->idx;
    p->fc++;
    LightLock_Unlock(&p->lock);
}

void fp_flush_ready(FramePool *p) {
    LightLock_Lock(&p->lock);
    while (p->rc > 0) {
        p->freeq[(p->fh + p->fc) % p->n] = p->readyq[p->rh];
        p->fc++;
        p->rh = (p->rh + 1) % p->n;
        p->rc--;
    }
    LightLock_Unlock(&p->lock);
}

int fp_free_count(FramePool *p) {
    LightLock_Lock(&p->lock);
    int v = p->fc;
    LightLock_Unlock(&p->lock);
    return v;
}

int fp_ready_count(FramePool *p) {
    LightLock_Lock(&p->lock);
    int v = p->rc;
    LightLock_Unlock(&p->lock);
    return v;
}
