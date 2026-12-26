#include "ringbuf.h"
#include <stdlib.h>
#include <string.h>

static void copy_in(RingBuf *rb, size_t pos, const u8 *src, size_t n) {
    size_t i = pos & rb->mask;
    size_t first = rb->cap - i;
    if (first > n) first = n;
    memcpy(rb->buf + i, src, first);
    if (n > first) memcpy(rb->buf, src + first, n - first);
}

static void copy_out(const RingBuf *rb, size_t pos, u8 *dst, size_t n) {
    size_t i = pos & rb->mask;
    size_t first = rb->cap - i;
    if (first > n) first = n;
    memcpy(dst, rb->buf + i, first);
    if (n > first) memcpy(dst + first, rb->buf, n - first);
}

bool rb_init(RingBuf *rb, size_t cap) {
    memset(rb, 0, sizeof *rb);
    if (cap < 4096 || (cap & (cap - 1)) != 0) return false;
    rb->buf = (u8 *)malloc(cap);
    if (!rb->buf) return false;
    rb->cap = cap;
    rb->mask = cap - 1;
    LightLock_Init(&rb->lock);
    return true;
}

void rb_free(RingBuf *rb) {
    free(rb->buf);
    memset(rb, 0, sizeof *rb);
}

u32 rb_reset(RingBuf *rb, u64 file_off) {
    LightLock_Lock(&rb->lock);
    rb->head = rb->tail = 0;
    rb->off_tail = file_off;
    u32 g = ++rb->gen;
    LightLock_Unlock(&rb->lock);
    return g;
}

size_t rb_used(RingBuf *rb) {
    LightLock_Lock(&rb->lock);
    size_t v = rb->head - rb->tail;
    LightLock_Unlock(&rb->lock);
    return v;
}

size_t rb_space(RingBuf *rb) {
    LightLock_Lock(&rb->lock);
    size_t v = rb->cap - (rb->head - rb->tail);
    LightLock_Unlock(&rb->lock);
    return v;
}

u32 rb_gen(RingBuf *rb) {
    LightLock_Lock(&rb->lock);
    u32 g = rb->gen;
    LightLock_Unlock(&rb->lock);
    return g;
}

u64 rb_tail_off(RingBuf *rb) {
    LightLock_Lock(&rb->lock);
    u64 v = rb->off_tail;
    LightLock_Unlock(&rb->lock);
    return v;
}

void rb_snapshot(RingBuf *rb, u32 *gen, u64 *head_off) {
    LightLock_Lock(&rb->lock);
    if (gen) *gen = rb->gen;
    if (head_off) *head_off = rb->off_tail + (u64)(rb->head - rb->tail);
    LightLock_Unlock(&rb->lock);
}

int rb_write_gen(RingBuf *rb, u32 gen, const void *src, size_t n) {
    int r;
    LightLock_Lock(&rb->lock);
    if (rb->gen != gen) {
        r = -1;
    } else if (rb->cap - (rb->head - rb->tail) < n) {
        r = 0;
    } else {
        copy_in(rb, rb->head, (const u8 *)src, n);
        rb->head += n;
        r = 1;
    }
    LightLock_Unlock(&rb->lock);
    return r;
}

size_t rb_peek(RingBuf *rb, void *dst, size_t n) {
    LightLock_Lock(&rb->lock);
    size_t avail = rb->head - rb->tail;
    if (n > avail) n = avail;
    if (n) copy_out(rb, rb->tail, (u8 *)dst, n);
    LightLock_Unlock(&rb->lock);
    return n;
}

size_t rb_read(RingBuf *rb, void *dst, size_t n) {
    LightLock_Lock(&rb->lock);
    size_t avail = rb->head - rb->tail;
    if (n > avail) n = avail;
    if (n) {
        copy_out(rb, rb->tail, (u8 *)dst, n);
        rb->tail += n;
        rb->off_tail += n;
    }
    LightLock_Unlock(&rb->lock);
    return n;
}

size_t rb_skip(RingBuf *rb, size_t n) {
    LightLock_Lock(&rb->lock);
    size_t avail = rb->head - rb->tail;
    if (n > avail) n = avail;
    rb->tail += n;
    rb->off_tail += n;
    LightLock_Unlock(&rb->lock);
    return n;
}

bool rb_seek_in_window(RingBuf *rb, u64 off) {
    bool ok = false;
    LightLock_Lock(&rb->lock);
    u64 head_off = rb->off_tail + (u64)(rb->head - rb->tail);
    if (off >= rb->off_tail && off <= head_off) {
        size_t d = (size_t)(off - rb->off_tail);
        rb->tail += d;
        rb->off_tail = off;
        ok = true;
    }
    LightLock_Unlock(&rb->lock);
    return ok;
}
