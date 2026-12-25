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
    {
        char nodes[4][16];
        int nn = bt_parse_player_nodes(
            "<node><node name=\"sep1\"/><node name=\"player0\"/><node name=\"player1;rm\"/>"
            "<node name=\"player0\"/><node name=\"player2\"/><node name=\"player12\"/></node>",
            nodes, 4);
        assert(nn == 3 && !strcmp(nodes[0], "player0") && !strcmp(nodes[1], "player2") && !strcmp(nodes[2], "player12"));
    }

    assert(bt_parse_addressed_player("method return\n   variant       object path \"/org/bluez/hci0/dev_AA_BB_CC_DD_EE_FF/player12\"\n",
                                     node, sizeof(node)) && !strcmp(node, "player12"));
    assert(!bt_parse_addressed_player("   variant  object path \"/org/bluez/hci0/dev_AA/player1;reboot\"\n", node, sizeof(node)));
    assert(!bt_parse_addressed_player("Error org.freedesktop.DBus.Error.InvalidArgs: No such property\n", node, sizeof(node)));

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
                    "                  variant                      string \"Say \"Hi\" (\"Live\") 晚风\"\n"
                    "               )\n"
                    "               dict entry(\n"
                    "                  string \"Duration\"\n"
                    "                  variant                      uint32 200000\n"
                    "               )\n"
                    "            ]\n"
                    "      )\n"
                    "   ]\n", &t);
    assert(!strcmp(t.status, "playing") && t.position_ms == 61000 && t.duration_ms == 200000);
    assert(!strcmp(t.title, "Say \"Hi\" (\"Live\") 晚风") && t.artist[0] == '\0');
    bt_parse_player("Error org.freedesktop.DBus.Error.UnknownObject\n", &t);
    assert(t.status[0] == '\0');

    /* A title longer than a screen line, and one with a line break in it: neither is lost. */
    static char reply[2048], longer[700];
    memset(longer, 'x', sizeof(longer) - 1);
    snprintf(reply, sizeof(reply), "         string \"Title\"\n         variant  string \"%s\"\n      )\n"
                                   "         string \"Artist\"\n         variant  string \"two\nlines\"\n      )\n"
                                   "         string \"Duration\"\n         variant  uint32 5\n      )\n", longer);
    bt_parse_player(reply, &t);
    assert(strlen(t.title) == sizeof(t.title) - 1 && !strcmp(t.artist, "two lines") && t.duration_ms == 5);

    printf("[PASS] test_btparse\n");
    return 0;
}
