#ifndef SIMPLEX_SX_WEBRTC_H_
#define SIMPLEX_SX_WEBRTC_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint64_t sxrtc_id;

typedef enum {
  SXRTC_LOCAL_SDP = 1,
  SXRTC_LOCAL_CANDIDATE = 2,
  SXRTC_ICE_STATE = 3,
  SXRTC_SELECTED_PAIR = 4,
  SXRTC_DC_OPEN = 5,
  SXRTC_DC_MESSAGE = 6,
  SXRTC_CLOSED = 7
} sxrtc_event_type;

typedef enum {
  SXRTC_PATH_LOCAL = 1,
  SXRTC_PATH_DIRECT = 2,
  SXRTC_PATH_RELAY = 3
} sxrtc_path;

typedef struct {
  uint32_t type;
  sxrtc_id pc;
  int64_t value;
  uint8_t *data;
  size_t len;
} sxrtc_event;

typedef struct {
  uint32_t abi_version;
  sxrtc_id (*pc_create)(const char *config_json);
  int (*pc_create_offer)(sxrtc_id pc, int ice_restart);
  int (*pc_create_answer)(sxrtc_id pc);
  int (*pc_set_remote)(sxrtc_id pc, const char *sdp_json);
  int (*pc_add_candidates)(sxrtc_id pc, const char *candidates_json);
  int (*dc_send)(sxrtc_id pc, const uint8_t *buf, size_t len);
  void (*pc_close)(sxrtc_id pc);
  void (*events_arm)(void (*wake)(int, void *), void *stable_ptr);
  size_t (*events_poll)(sxrtc_event *out, size_t max);
  void (*free)(void *p);
} sxrtc_api;

typedef struct {
  void *ctl;
  char *(*encrypt_media)(void *ctl, char *key, char *frame, int len);
  char *(*decrypt_media)(char *key, char *frame, int len);
  void (*free)(void *p);
  void (*set_webrtc_api)(const sxrtc_api *api);
} sx_core_api;

int sx_webrtc_init(const sx_core_api *core);

#ifdef __cplusplus
}
#endif

#endif
