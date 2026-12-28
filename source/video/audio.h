/* 音声出力の抽象(AACのフレームを渡すと鳴る) */
#ifndef VIDEO_AUDIO_H
#define VIDEO_AUDIO_H
#include <3ds.h>
#include <stdbool.h>
#include <stddef.h>

typedef struct AudioOps {
    bool (*open)(const u8 *asc, size_t asc_len, char *err, size_t en);
    void (*close)(void);
    int  (*free_slots)(void);                             /* 追加できる数 */
    void (*push)(const u8 *frame, size_t n, u32 pts_ms);
    void (*flush)(void);
    void (*set_playing)(bool playing);
    bool (*position)(u32 *ms);                            /* 今鳴っている時刻 */
} AudioOps;

extern const AudioOps audio_ndsp_ops;

/* 切り分け用: テスト音への切り替えと、解読結果の数値 */
extern volatile bool adbg_tone;
extern volatile u32 audio_gain; /* 音量の倍率 1..8 */
extern volatile u32 adbg_rate, adbg_ch, adbg_peak, adbg_frames, adbg_errors, adbg_rc;
#endif
