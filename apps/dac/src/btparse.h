#ifndef BTPARSE_H
#define BTPARSE_H

/* Text parsers for bluealsa-cli and dbus-send output; no I/O. */

typedef struct {
    char status[16];            /* "playing", "paused", ... ; empty = no AVRCP player */
    char title[160], artist[128], album[128];
    unsigned duration_ms, position_ms;
} BtTrack;

/* From `bluealsa-cli list-pcms`: the PCM a phone is sending into. 1 = found. */
int  bt_parse_sink_pcm(const char *list, char *path, int path_cap, char mac[18]);
/* From `bluealsa-cli info PATH`: 0 when there is no sampling rate. */
int  bt_parse_pcm_info(const char *info, char *codec, int codec_cap);
/* From dbus-send Get of org.bluez.MediaControl1.Player: the player the phone is addressing. 1 = found. */
int  bt_parse_addressed_player(const char *reply, char *out, int cap);
/* From Introspect of the device object: the first "playerN" child, when there is no addressed one. */
int  bt_parse_player_node(const char *xml, char *out, int cap);
/* From Introspect of the device object: all unique "player<digits>" children (up to max_nodes). */
int  bt_parse_player_nodes(const char *xml, char out[][16], int max_nodes);
/* From dbus-send --print-reply of Properties.GetAll on org.bluez.MediaPlayer1. */
void bt_parse_player(const char *reply, BtTrack *t);

#endif
