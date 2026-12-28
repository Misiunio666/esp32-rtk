#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    NMEA_UNKNOWN = 0,
    NMEA_GGA,
    NMEA_RMC,
    NMEA_PQTMEPE,
} nmea_type_t;

typedef struct {
    uint8_t hour, min;
    float   sec;
} nmea_time_t;

typedef struct {
    nmea_time_t time;
    bool   has_position;
    double lat, lon;        // degrees, +N / +E
    int    quality;         // 0 none, 1 GPS, 2 DGPS, 4 RTK fixed, 5 RTK float, 6 DR
    int    num_sats;
    float  hdop;
    double alt_msl;         // m above geoid
    double geoid_sep;       // m, ellipsoidal height = alt_msl + geoid_sep
    float  diff_age;        // s since last correction, -1 if not present
    int    diff_station;    // -1 if not present
} nmea_gga_t;

typedef struct {
    nmea_time_t time;
    bool     valid;         // status 'A'
    double   lat, lon;
    float    speed_kn, course_deg;
    uint8_t  day, month;
    uint16_t year;          // 0 if date not present
} nmea_rmc_t;

// Quectel $PQTMEPE: estimated position error [m]. LC29H(DA) has no GST.
typedef struct {
    float north, east, down;
    float h, v3d;           // 2D (horizontal) and 3D error
} nmea_epe_t;

bool nmea_checksum_ok(const char *line);
nmea_type_t nmea_sentence_type(const char *line);

bool nmea_parse_gga(const char *line, nmea_gga_t *out);
bool nmea_parse_rmc(const char *line, nmea_rmc_t *out);
bool nmea_parse_epe(const char *line, nmea_epe_t *out);

// UTC seconds since 1970 from an RMC date and time (whole seconds), or -1 if
// the RMC has no plausible date (missing, or the receiver's 1980 default).
int64_t nmea_rmc_unix_time(const nmea_rmc_t *rmc);

// Builds "$<body>*CS\r\n". Returns the length, or 0 if it does not fit.
size_t nmea_build(char *out, size_t out_len, const char *body);
