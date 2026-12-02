/*
 * Monis Wireless Display Streaming over Wi-Fi (Miracast / Cast Subsystem)
 * Provides TV discovery via SSDP / mDNS UDP broadcast probing,
 * 60 FPS frame capture and rate clamping, and telemetry via /proc/cast.
 */
#pragma once

#ifdef __KERNEL__
#include "types.h"
#else
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#endif
#include <monis/abi.h>

#define CAST_DEFAULT_PORT     7236
#define CAST_DISCOVERY_PORT   1900
#define CAST_MDNS_PORT        5353
#define CAST_MAX_TARGETS      8
#define CAST_TARGET_NAME_LEN  32
#define CAST_CLAMPED_FPS      60
#define CAST_PACKET_MAGIC     0x4C554D4341535431ULL /* "LUMCAST1" */

/* Streaming States */
typedef enum {
    CAST_STATE_IDLE = 0,
    CAST_STATE_DISCOVERING,
    CAST_STATE_CONNECTING,
    CAST_STATE_STREAMING,
    CAST_STATE_PAUSED,
    CAST_STATE_ERROR
} cast_state_t;

/* Discovered Smart TV / Display Receiver */
struct cast_target {
    char name[CAST_TARGET_NAME_LEN];
    uint32_t ip;               /* Network byte order */
    char ip_str[16];           /* Dotted-decimal string */
    uint16_t port;
    char model[32];            /* e.g. "LG webOS Smart TV", "Samsung Tizen" */
    char protocol[16];         /* "SSDP", "mDNS", "Miracast" */
    uint64_t last_seen_ms;
};

/* Telemetry statistics */
struct cast_stats {
    uint64_t frames_sent;
    uint64_t frames_dropped;
    uint64_t bytes_sent;
    uint32_t current_fps;
    uint32_t clamped_fps;      /* Clamped to 60 FPS */
    uint32_t stream_width;
    uint32_t stream_height;
    uint32_t packets_sent;
    uint64_t start_time_ms;
};

/* Wireless Cast Manager */
struct cast_manager {
    cast_state_t state;
    bool active;
    char target_name[CAST_TARGET_NAME_LEN];
    uint32_t target_ip;        /* Network byte order */
    char target_ip_str[16];
    uint16_t target_port;
    struct cast_stats stats;
    struct cast_target discovered[CAST_MAX_TARGETS];
    int num_discovered;
    uint64_t last_frame_time_ms;
    uint32_t frame_sequence;
};

#ifdef __cplusplus
extern "C" {
#endif

/* Wireless Cast Core API */
void cast_init(void);
int cast_start(const char *target_ip, uint16_t port);
int cast_stop(void);
struct cast_manager *cast_status(void);
int cast_discover(void);
void cast_capture_and_stream(void);
void cast_publish_proc(void);
int cast_handle_command(const char *cmd, size_t len);

#ifdef __cplusplus
}
#endif
