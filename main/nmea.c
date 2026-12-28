#include "nmea.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NMEA_MAX_FIELDS 24
#define NMEA_BUF_LEN    256

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

bool nmea_checksum_ok(const char *line)
{
    if (line[0] != '$') return false;

    uint8_t cs = 0;
    const char *p = line + 1;
    while (*p && *p != '*') cs ^= (uint8_t)*p++;
    if (*p != '*') return false;

    int hi = hexval(p[1]), lo = hexval(p[2]);
    if (hi < 0 || lo < 0) return false;
    return cs == (uint8_t)((hi << 4) | lo);
}

nmea_type_t nmea_sentence_type(const char *line)
{
    if (!strncmp(line, "$PQTMEPE,", 9)) return NMEA_PQTMEPE;

    // "$ttSSS," - any talker (GP, GN, GL, ...)
    if (line[0] != '$' || strlen(line) < 7 || line[6] != ',') return NMEA_UNKNOWN;
    const char *s = line + 3;
    if (!strncmp(s, "GGA", 3)) return NMEA_GGA;
    if (!strncmp(s, "RMC", 3)) return NMEA_RMC;
    return NMEA_UNKNOWN;
}

// Copies the sentence body (between '$' and '*') into buf and splits it on
// commas in place. Empty fields are kept (unlike strtok).
static int split_fields(const char *line, char *buf, size_t buf_len, char **fields)
{
    const char *start = line[0] == '$' ? line + 1 : line;
    const char *end = strchr(start, '*');
    size_t len = end ? (size_t)(end - start) : strlen(start);
    if (len >= buf_len) return 0;
    memcpy(buf, start, len);
    buf[len] = '\0';

    int n = 0;
    fields[n++] = buf;
    for (char *p = buf; *p && n < NMEA_MAX_FIELDS; p++) {
        if (*p == ',') {
            *p = '\0';
            fields[n++] = p + 1;
        }
    }
    return n;
}

static bool parse_time(const char *f, nmea_time_t *t)
{
    if (strlen(f) < 6) return false;
    t->hour = (f[0] - '0') * 10 + (f[1] - '0');
    t->min  = (f[2] - '0') * 10 + (f[3] - '0');
    t->sec  = strtof(f + 4, NULL);
    return true;
}

// "ddmm.mmmmmmm" + hemisphere -> signed degrees. Needs double: RTK-grade
// NMEA carries ~1 mm resolution which float cannot represent.
static bool parse_coord(const char *val, const char *hemi, double *out)
{
    if (!val[0] || !hemi[0]) return false;
    double v = strtod(val, NULL);
    int deg = (int)(v / 100.0);
    double d = deg + (v - deg * 100.0) / 60.0;
    if (hemi[0] == 'S' || hemi[0] == 'W') d = -d;
    *out = d;
    return true;
}

#define FIELD(i) ((i) < n ? f[(i)] : "")

bool nmea_parse_gga(const char *line, nmea_gga_t *out)
{
    char buf[NMEA_BUF_LEN];
    char *f[NMEA_MAX_FIELDS];
    int n = split_fields(line, buf, sizeof(buf), f);
    if (n < 10) return false;

    memset(out, 0, sizeof(*out));
    parse_time(FIELD(1), &out->time);
    out->has_position = parse_coord(FIELD(2), FIELD(3), &out->lat) &&
                        parse_coord(FIELD(4), FIELD(5), &out->lon);
    out->quality      = atoi(FIELD(6));
    out->num_sats     = atoi(FIELD(7));
    out->hdop         = strtof(FIELD(8), NULL);
    out->alt_msl      = strtod(FIELD(9), NULL);
    out->geoid_sep    = strtod(FIELD(11), NULL);
    out->diff_age     = FIELD(13)[0] ? strtof(FIELD(13), NULL) : -1.0f;
    out->diff_station = FIELD(14)[0] ? atoi(FIELD(14)) : -1;
    return true;
}

bool nmea_parse_rmc(const char *line, nmea_rmc_t *out)
{
    char buf[NMEA_BUF_LEN];
    char *f[NMEA_MAX_FIELDS];
    int n = split_fields(line, buf, sizeof(buf), f);
    if (n < 10) return false;

    memset(out, 0, sizeof(*out));
    parse_time(FIELD(1), &out->time);
    out->valid = FIELD(2)[0] == 'A';
    parse_coord(FIELD(3), FIELD(4), &out->lat);
    parse_coord(FIELD(5), FIELD(6), &out->lon);
    out->speed_kn   = strtof(FIELD(7), NULL);
    out->course_deg = strtof(FIELD(8), NULL);

    const char *d = FIELD(9);
    if (strlen(d) == 6) {
        out->day   = (d[0] - '0') * 10 + (d[1] - '0');
        out->month = (d[2] - '0') * 10 + (d[3] - '0');
        int yy     = (d[4] - '0') * 10 + (d[5] - '0');
        // Two-digit year: 80-99 is 19xx. LC29H reports 060180 (GPS epoch,
        // 1980-01-06) until it has decoded the time.
        out->year  = yy >= 80 ? 1900 + yy : 2000 + yy;
    }
    return true;
}

int64_t nmea_rmc_unix_time(const nmea_rmc_t *rmc)
{
    if (rmc->year < 2020 || rmc->month < 1 || rmc->month > 12 || rmc->day < 1 || rmc->day > 31) return -1;

    // Days since 1970-01-01 for a proleptic Gregorian date (H. Hinnant's days_from_civil)
    int y = rmc->year - (rmc->month <= 2);
    int era = y / 400;
    int yoe = y - era * 400;
    int mp = (rmc->month + 9) % 12;     // March = 0
    int doy = (153 * mp + 2) / 5 + rmc->day - 1;
    int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int64_t days = (int64_t)era * 146097 + doe - 719468;

    return days * 86400 + rmc->time.hour * 3600 + rmc->time.min * 60 + (int)rmc->time.sec;
}

// $PQTMEPE,<MsgVer>,<North>,<East>,<Down>,<2D>,<3D>
bool nmea_parse_epe(const char *line, nmea_epe_t *out)
{
    char buf[NMEA_BUF_LEN];
    char *f[NMEA_MAX_FIELDS];
    int n = split_fields(line, buf, sizeof(buf), f);
    if (n < 7 || atoi(FIELD(1)) != 2 || !FIELD(4)[0] || !FIELD(5)[0]) return false;

    out->north = strtof(FIELD(2), NULL);
    out->east  = strtof(FIELD(3), NULL);
    out->down  = strtof(FIELD(4), NULL);
    out->h     = strtof(FIELD(5), NULL);
    out->v3d   = strtof(FIELD(6), NULL);
    return true;
}

size_t nmea_build(char *out, size_t out_len, const char *body)
{
    uint8_t cs = 0;
    for (const char *p = body; *p; p++) cs ^= (uint8_t)*p;
    int n = snprintf(out, out_len, "$%s*%02X\r\n", body, cs);
    return (n > 0 && (size_t)n < out_len) ? (size_t)n : 0;
}
