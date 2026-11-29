#ifndef TUSB_CONFIG_H
#define TUSB_CONFIG_H

#ifdef __cplusplus
extern "C" {
#endif

#define BOARD_TUD_RHPORT      0
#define BOARD_TUD_MAX_SPEED   OPT_MODE_DEFAULT_SPEED

#define CFG_TUD_ENABLED       1
#define CFG_TUD_MAX_SPEED     BOARD_TUD_MAX_SPEED

#define CFG_TUD_ENDPOINT0_SIZE  64

#define CFG_TUD_HID             1
#define CFG_TUD_CDC             1
#define CFG_TUD_MIDI            0
#define CFG_TUD_VENDOR          0

/* MSC is only on the player. led_test and flashprobe share this header and
 * usb_descriptors.c but implement no tud_msc_* callbacks, so enabling it there
 * would fail to link. The player target defines RPFM_WITH_MSC. */
#ifdef RPFM_WITH_MSC
#define CFG_TUD_MSC             1
#else
#define CFG_TUD_MSC             0
#endif

#define CFG_TUD_HID_EP_BUFSIZE  64
#define CFG_TUD_CDC_EP_BUFSIZE  64
#define CFG_TUD_CDC_RX_BUFSIZE  64
#define CFG_TUD_CDC_TX_BUFSIZE  64

/* Bulk endpoint size. Full speed allows 8/16/32/64; 64 is the fastest a
 * full-speed bulk pipe can do, so take it. */
#define CFG_TUD_MSC_EP_BUFSIZE  64

#define CFG_TUSB_MEM_ALIGN     __attribute__((aligned(4)))

#ifdef __cplusplus
}
#endif

#endif
