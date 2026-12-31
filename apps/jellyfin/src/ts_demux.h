#ifndef TS_DEMUX_H
#define TS_DEMUX_H

/*
 * Lightweight header-only 188-byte MPEG-TS video PES demuxer.
 * Extracts Annex-B H.264 (stream_type 0x1B) / HEVC (0x24) access units and
 * 90 kHz PTS converted to microseconds (handling 33-bit wrap cleanly).
 *
 * ZERO external dependencies (100% host-testable).
 */

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define TS_PACKET_SIZE 188
#define TS_MAX_AU_SIZE (8u * 1024u * 1024u)

typedef void (*TsDemuxAuCb)(const uint8_t *data, size_t len, int64_t pts_us, void *ud);

typedef struct {
    uint8_t     sync_buf[TS_PACKET_SIZE];
    size_t      sync_len;

    uint16_t    pmt_pid;
    uint16_t    video_pid;
    uint8_t     video_stream_type; /* 0x1B = H.264, 0x24 = HEVC */

    uint8_t    *au_buf;
    size_t      au_len;
    size_t      au_cap;
    int64_t     au_pts_us;
    int         au_has_pts;
    int         au_overflow;

    int         pts_base_set;
    uint64_t    pts_prev_90k;
    int64_t     pts_wrap_offset;

    uint8_t     pes_hdr[32];
    size_t      pes_hdr_got;
    size_t      pes_hdr_need;
    size_t      pes_skip_rem;
    int         pes_in_hdr;
    int         pes_is_video;

    TsDemuxAuCb on_au;
    void       *ud;
} TsDemux;

static inline void ts_demux_init(TsDemux *d, TsDemuxAuCb on_au, void *ud) {
    if (!d) return;
    memset(d, 0, sizeof(*d));
    d->pmt_pid = 0xFFFFu;
    d->video_pid = 0xFFFFu;
    d->on_au = on_au;
    d->ud = ud;
}

static inline void ts_demux_free(TsDemux *d) {
    if (!d) return;
    free(d->au_buf);
    d->au_buf = NULL;
    d->au_len = 0;
    d->au_cap = 0;
}

static inline int64_t ts_demux_parse_pts90k(const uint8_t *p) {
    uint64_t b0 = (uint64_t)((p[0] >> 1) & 0x07u);
    uint64_t b1 = (uint64_t)p[1];
    uint64_t b2 = (uint64_t)((p[2] >> 1) & 0x7Fu);
    uint64_t b3 = (uint64_t)p[3];
    uint64_t b4 = (uint64_t)((p[4] >> 1) & 0x7Fu);
    return (int64_t)((b0 << 30) | (b1 << 22) | (b2 << 15) | (b3 << 7) | b4);
}

static inline int64_t ts_demux_pts_to_us(TsDemux *d, uint64_t pts90k) {
    const uint64_t period = (1ULL << 33);
    if (!d->pts_base_set) {
        d->pts_base_set = 1;
        d->pts_prev_90k = pts90k;
        d->pts_wrap_offset = 0;
    } else {
        int64_t diff = (int64_t)pts90k - (int64_t)d->pts_prev_90k;
        if (diff < -(int64_t)(period / 2)) {
            d->pts_wrap_offset += (int64_t)period;
        } else if (diff > (int64_t)(period / 2)) {
            d->pts_wrap_offset -= (int64_t)period;
        }
        d->pts_prev_90k = pts90k;
    }
    int64_t total90k = d->pts_wrap_offset + (int64_t)pts90k;
    /* Convert 90 kHz ticks to microseconds without overflow */
    return (total90k / 90) * 1000 + ((total90k % 90) * 1000) / 90;
}

static inline void ts_demux_emit_au(TsDemux *d) {
    if (d->au_len > 0 && !d->au_overflow && d->on_au) {
        d->on_au(d->au_buf, d->au_len, d->au_has_pts ? d->au_pts_us : -1, d->ud);
    }
    d->au_len = 0;
    d->au_pts_us = -1;
    d->au_has_pts = 0;
    d->au_overflow = 0;
}

static inline void ts_demux_flush(TsDemux *d) {
    if (!d) return;
    ts_demux_emit_au(d);
}

static inline void ts_demux_append_payload(TsDemux *d, const uint8_t *data, size_t len) {
    if (len == 0 || d->au_overflow) return;
    if (d->au_len + len > TS_MAX_AU_SIZE) {
        d->au_overflow = 1;
        d->au_len = 0;
        return;
    }
    if (d->au_len + len > d->au_cap) {
        size_t ncap = d->au_cap ? d->au_cap : 65536u;
        while (ncap < d->au_len + len) ncap *= 2u;
        if (ncap > TS_MAX_AU_SIZE) ncap = TS_MAX_AU_SIZE;
        uint8_t *nb = (uint8_t *)realloc(d->au_buf, ncap);
        if (!nb) {
            d->au_overflow = 1;
            d->au_len = 0;
            return;
        }
        d->au_buf = nb;
        d->au_cap = ncap;
    }
    memcpy(d->au_buf + d->au_len, data, len);
    d->au_len += len;
}

static inline void ts_demux_parse_pat(TsDemux *d, const uint8_t *p, size_t len) {
    if (len < 1) return;
    size_t ptr = p[0];
    if (1 + ptr + 8 > len) return;
    const uint8_t *sec = p + 1 + ptr;
    size_t sec_avail = len - (1 + ptr);
    if (sec[0] != 0x00) return; /* table_id PAT */
    size_t sec_len = ((size_t)(sec[1] & 0x0Fu) << 8) | sec[2];
    if (sec_len + 3 > sec_avail) sec_len = sec_avail - 3;
    if (sec_len < 9) return;
    size_t pos = 8;
    while (pos + 4 <= sec_len + 3 - 4) {
        uint16_t prog = (uint16_t)(((uint16_t)sec[pos] << 8) | sec[pos + 1]);
        uint16_t pid = (uint16_t)(((uint16_t)(sec[pos + 2] & 0x1Fu) << 8) | sec[pos + 3]);
        if (prog != 0) {
            d->pmt_pid = pid;
            return;
        }
        pos += 4;
    }
}

static inline void ts_demux_parse_pmt(TsDemux *d, const uint8_t *p, size_t len) {
    if (len < 1) return;
    size_t ptr = p[0];
    if (1 + ptr + 12 > len) return;
    const uint8_t *sec = p + 1 + ptr;
    size_t sec_avail = len - (1 + ptr);
    if (sec[0] != 0x02) return; /* table_id PMT */
    size_t sec_len = ((size_t)(sec[1] & 0x0Fu) << 8) | sec[2];
    if (sec_len + 3 > sec_avail) sec_len = sec_avail - 3;
    if (sec_len < 13) return;
    size_t prog_info_len = ((size_t)(sec[10] & 0x0Fu) << 8) | sec[11];
    size_t pos = 12 + prog_info_len;
    size_t end = (sec_len + 3 > 4) ? (sec_len + 3 - 4) : 0;
    while (pos + 5 <= end) {
        uint8_t stype = sec[pos];
        uint16_t epid = (uint16_t)(((uint16_t)(sec[pos + 1] & 0x1Fu) << 8) | sec[pos + 2]);
        size_t es_info_len = ((size_t)(sec[pos + 3] & 0x0Fu) << 8) | sec[pos + 4];
        if (stype == 0x1Bu || stype == 0x24u) {
            d->video_pid = epid;
            d->video_stream_type = stype;
            return;
        }
        pos += 5 + es_info_len;
    }
}

static inline void ts_demux_feed_pes(TsDemux *d, const uint8_t *p, size_t len, int pusi) {
    if (pusi) {
        if (d->pes_is_video) ts_demux_emit_au(d);
        d->pes_hdr_got = 0;
        d->pes_hdr_need = 9;
        d->pes_skip_rem = 0;
        d->pes_in_hdr = 1;
        d->pes_is_video = 0;
    }
    size_t off = 0;
    while (off < len && d->pes_in_hdr) {
        size_t want = d->pes_hdr_need - d->pes_hdr_got;
        if (want > sizeof(d->pes_hdr) - d->pes_hdr_got) {
            want = sizeof(d->pes_hdr) - d->pes_hdr_got;
        }
        size_t take = (len - off < want) ? (len - off) : want;
        memcpy(d->pes_hdr + d->pes_hdr_got, p + off, take);
        d->pes_hdr_got += take;
        off += take;

        if (d->pes_hdr_got == 9 && d->pes_hdr_need == 9) {
            if (d->pes_hdr[0] != 0x00 || d->pes_hdr[1] != 0x00 || d->pes_hdr[2] != 0x01 ||
                d->pes_hdr[3] < 0xE0 || d->pes_hdr[3] > 0xEF) {
                d->pes_in_hdr = 0;
                d->pes_is_video = 0;
                return;
            }
            d->pes_is_video = 1;
            size_t hlen = d->pes_hdr[8];
            if (9 + hlen <= sizeof(d->pes_hdr)) {
                d->pes_hdr_need = 9 + hlen;
            } else {
                d->pes_hdr_need = 9 + (hlen >= 10 ? 10 : hlen);
            }
            if (d->pes_hdr_got >= d->pes_hdr_need) {
                /* Fall through to finalize */
            } else {
                continue;
            }
        }
        if (d->pes_hdr_got >= d->pes_hdr_need) {
            size_t hlen = d->pes_hdr[8];
            uint8_t flags = d->pes_hdr[7];
            d->au_has_pts = 0;
            d->au_pts_us = -1;
            if ((flags & 0x80u) && hlen >= 5 && d->pes_hdr_got >= 14) {
                uint64_t pts90 = (uint64_t)ts_demux_parse_pts90k(d->pes_hdr + 9);
                d->au_pts_us = ts_demux_pts_to_us(d, pts90);
                d->au_has_pts = 1;
            }
            if (9 + hlen > d->pes_hdr_got) {
                d->pes_skip_rem = (9 + hlen) - d->pes_hdr_got;
            } else {
                d->pes_skip_rem = 0;
            }
            d->pes_in_hdr = 0;
        }
    }
    if (!d->pes_in_hdr && d->pes_skip_rem > 0 && off < len) {
        size_t sk = (len - off < d->pes_skip_rem) ? (len - off) : d->pes_skip_rem;
        off += sk;
        d->pes_skip_rem -= sk;
    }
    if (!d->pes_in_hdr && d->pes_skip_rem == 0 && d->pes_is_video && off < len) {
        ts_demux_append_payload(d, p + off, len - off);
    }
}

static inline void ts_demux_packet(TsDemux *d, const uint8_t *pkt) {
    if (pkt[0] != 0x47) return;
    int pusi = (pkt[1] & 0x40u) != 0;
    uint16_t pid = (uint16_t)(((uint16_t)(pkt[1] & 0x1Fu) << 8) | pkt[2]);
    uint8_t afc = (pkt[3] >> 4) & 0x03u;
    if ((afc & 0x01u) == 0) return; /* no payload */
    size_t off = 4;
    if (afc & 0x02u) {
        if (off >= TS_PACKET_SIZE) return;
        size_t alen = pkt[off];
        off += 1 + alen;
    }
    if (off >= TS_PACKET_SIZE) return;
    const uint8_t *pay = pkt + off;
    size_t plen = TS_PACKET_SIZE - off;

    if (pid == 0x0000u && pusi) {
        ts_demux_parse_pat(d, pay, plen);
    } else if (pid == d->pmt_pid && d->pmt_pid != 0xFFFFu && pusi) {
        ts_demux_parse_pmt(d, pay, plen);
    } else if (pid == d->video_pid && d->video_pid != 0xFFFFu) {
        ts_demux_feed_pes(d, pay, plen, pusi);
    } else if (d->video_pid == 0xFFFFu && pusi && plen >= 4 &&
               pay[0] == 0x00 && pay[1] == 0x00 && pay[2] == 0x01 &&
               pay[3] >= 0xE0 && pay[3] <= 0xEF) {
        /* Fallback when PAT/PMT absent: lock onto first video PES stream */
        d->video_pid = pid;
        ts_demux_feed_pes(d, pay, plen, 1);
    }
}

static inline void ts_demux_feed(TsDemux *d, const uint8_t *data, size_t len) {
    if (!d || !data || len == 0) return;
    size_t off = 0;
    while (off < len) {
        if (d->sync_len == 0) {
            if (data[off] != 0x47) {
                off++;
                continue;
            }
            if (len - off >= TS_PACKET_SIZE) {
                if (len - off == TS_PACKET_SIZE || data[off + TS_PACKET_SIZE] == 0x47) {
                    ts_demux_packet(d, data + off);
                    off += TS_PACKET_SIZE;
                    continue;
                }
                off++;
                continue;
            }
        }
        size_t need = TS_PACKET_SIZE - d->sync_len;
        size_t take = (len - off < need) ? (len - off) : need;
        memcpy(d->sync_buf + d->sync_len, data + off, take);
        d->sync_len += take;
        off += take;
        if (d->sync_len == TS_PACKET_SIZE) {
            if (d->sync_buf[0] == 0x47) {
                ts_demux_packet(d, d->sync_buf);
                d->sync_len = 0;
            } else {
                size_t shift = 1;
                while (shift < TS_PACKET_SIZE && d->sync_buf[shift] != 0x47) shift++;
                memmove(d->sync_buf, d->sync_buf + shift, TS_PACKET_SIZE - shift);
                d->sync_len = TS_PACKET_SIZE - shift;
            }
        }
    }
}

#endif /* TS_DEMUX_H */
