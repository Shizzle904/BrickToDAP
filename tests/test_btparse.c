#include "btparse.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    char path[160], mac[18], codec[32], node[16];
    assert(bt_parse_sink_pcm("/org/bluealsa/hci0/dev_AA_BB_CC_DD_EE_FF/a2dpsnk/source\n", path, sizeof(path), mac));
    assert(!strcmp(mac, "AA:BB:CC:DD:EE:FF") && strstr(path, "/a2dpsnk/source"));
    /* A headset we are sending to is not a phone sending to us */
    assert(!bt_parse_sink_pcm("/org/bluealsa/hci0/dev_AA_BB_CC_DD_EE_FF/a2dpsrc/sink\n", path, sizeof(path), mac));
    /* Anything that is not a MAC never reaches a command line */
    assert(!bt_parse_sink_pcm("/org/bluealsa/hci0/dev_$(reboot)______x/a2dpsnk/source\n", path, sizeof(path), mac));
    assert(!bt_parse_sink_pcm("", path, sizeof(path), mac));

    assert(bt_parse_pcm_info("Channels: 2\nSampling: 44100 Hz\nSelected codec: AAC\n", codec, sizeof(codec)) == 44100);
    assert(!strcmp(codec, "AAC"));
    assert(bt_parse_pcm_info("Device: x\n", codec, sizeof(codec)) == 0);

    assert(bt_parse_player_node("<node><node name=\"sep1\"/><node name=\"player0\"/></node>", node, sizeof(node)));
    assert(!strcmp(node, "player0"));
    assert(!bt_parse_player_node("<node><node name=\"sep1\"/></node>", node, sizeof(node)));

    BtTrack t;
    bt_parse_player("method return time=1.0 sender=:1.3\n"
                    "   array [\n"
                    "      dict entry(\n"
                    "         string \"Status\"\n"
                    "         variant             string \"playing\"\n"
                    "      )\n"
                    "      dict entry(\n"
                    "         string \"Position\"\n"
                    "         variant             uint32 61000\n"
                    "      )\n"
                    "      dict entry(\n"
                    "         string \"Track\"\n"
                    "         variant             array [\n"
                    "               dict entry(\n"
                    "                  string \"Title\"\n"
                    "                  variant                      string \"Say \"Hi\" 晚风\"\n"
                    "               )\n"
                    "               dict entry(\n"
                    "                  string \"Duration\"\n"
                    "                  variant                      uint32 200000\n"
                    "               )\n"
                    "            ]\n"
                    "      )\n"
                    "   ]\n", &t);
    assert(!strcmp(t.status, "playing") && t.position_ms == 61000 && t.duration_ms == 200000);
    assert(!strcmp(t.title, "Say \"Hi\" 晚风") && t.artist[0] == '\0');
    bt_parse_player("Error org.freedesktop.DBus.Error.UnknownObject\n", &t);
    assert(t.status[0] == '\0');

    printf("[PASS] test_btparse\n");
    return 0;
}
