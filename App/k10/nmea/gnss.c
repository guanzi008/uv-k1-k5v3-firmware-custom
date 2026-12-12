#include "gnss.h"
#include "fields.h"

#include <string.h>

static int hex_digit(char c)
{
    if (digit(c)) {
        return c - '0';
    }
    c &= 0x5f;
    return c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

#ifdef K10_GNSS_FIXED
typedef uint32_t nmea_time_t; /* Milliseconds since midnight. */
typedef int32_t nmea_value_t;
enum { TIME_SCALE = 1000, MINUTE_SCALE = 1000000, VALUE_SCALE = 10000 };

/* Keep the fractional digits needed by the caller, while validating the
 * rest of the field. The bounded fixed-point representation avoids pulling
 * floating-point code into the APRS release. */
static bool fixed_field(const char *s, size_t length, unsigned places, int32_t *value)
{
    while (length && *s == ' ') {
        ++s;
        --length;
    }
    const bool negative = length && *s == '-';
    if (length && (negative || *s == '+')) {
        ++s;
        --length;
    }
    uint32_t n = 0;
    unsigned digits = 0;
    bool fraction = false, remainder = false;
    while (length--) {
        const char c = *s++;
        if (c == '.' && !fraction) {
            fraction = true;
            continue;
        }
        if (!digit(c) || ++digits > 16)
            return false;
        if (fraction && !places) {
            remainder |= c != '0';
            continue;
        }
        if (n > (INT32_MAX - 9u) / 10u)
            return false;
        n = 10u * n + (unsigned)(c - '0');
        places -= fraction;
    }
    while (places--) {
        if (n > INT32_MAX / 10u)
            return false;
        n *= 10u;
    }
    /* Preserve the sign of a nonzero value below the storage resolution. */
    if (!n && remainder)
        n = 1;
    *value = negative ? -(int32_t)n : (int32_t)n;
    return digits != 0;
}
#define parse_value(s, n, places, value) fixed_field(s, n, places, value)
#else
typedef double nmea_time_t;
typedef double nmea_value_t;
enum { TIME_SCALE = 1, MINUTE_SCALE = 1, VALUE_SCALE = 1 };
#define parse_value(s, n, places, value) decimal_field(s, n, value)
#endif

static uint32_t whole_seconds(nmea_time_t time)
{
    return (uint32_t)time / TIME_SCALE;
}

static bool utc_second(const char *field, nmea_time_t *second)
{
    unsigned hour, minute;
    nmea_value_t sec;
    size_t length = strlen(field);
    if (length < 6 || !unsigned_field(field, 2, &hour) ||
        !unsigned_field(field + 2, 2, &minute) || !digit(field[4]) || !digit(field[5]) ||
        (length > 6 && field[6] != '.') ||
        !parse_value(field + 4, length - 4, 3, &sec) || sec >= 60 * TIME_SCALE ||
        hour > 23 || minute > 59) {
        return false;
    }
    *second = (3600 * hour + 60 * minute) * TIME_SCALE + sec;
    return true;
}

static bool coordinate(const char *field, const char *hemisphere, size_t degree_digits, nmea_value_t *result)
{
    unsigned degrees;
    nmea_value_t minutes;
    size_t length = strlen(field);
    if (length < degree_digits + 2 || !unsigned_field(field, degree_digits, &degrees) ||
        !digit(field[degree_digits]) || !digit(field[degree_digits + 1]) ||
        (length > degree_digits + 2 && field[degree_digits + 2] != '.') ||
        !parse_value(field + degree_digits, length - degree_digits, 6, &minutes) || minutes >= 60 * MINUTE_SCALE ||
        strlen(hemisphere) != 1) {
        return false;
    }
    bool latitude = degree_digits == 2;
    bool negative = *hemisphere == (latitude ? 'S' : 'W');
    const unsigned limit = latitude ? 90 : 180;
    if ((!negative && *hemisphere != (latitude ? 'N' : 'E')) ||
        degrees > limit || (degrees == limit && minutes != 0)) {
        return false;
    }
#ifdef K10_GNSS_FIXED
    const nmea_value_t value = degrees * 10000000u + (minutes + 3u) / 6u;
#else
    const nmea_value_t value = degrees + minutes / 60;
#endif
    *result = negative ? -value : value;
    return true;
}

static bool rmc(struct gnss_receiver *rx, char *field[], uint32_t now_ms)
{
    if (strcmp(field[2], "V") == 0) {
        rx->valid = false;
        rx->gga_valid = false;
        return true;
    }
    struct gnss_fix fix = {0};
    unsigned day, month, year;
    nmea_time_t second;
    if (strcmp(field[2], "A") != 0 || !utc_second(field[1], &second) ||
#ifdef K10_GNSS_FIXED
        !coordinate(field[3], field[4], 2, &fix.latitude_e7) ||
        !coordinate(field[5], field[6], 3, &fix.longitude_e7) ||
#else
        !coordinate(field[3], field[4], 2, &fix.latitude_deg) ||
        !coordinate(field[5], field[6], 3, &fix.longitude_deg) ||
#endif
        strlen(field[9]) != 6 || !unsigned_field(field[9], 2, &day) ||
        !unsigned_field(field[9] + 2, 2, &month) || !unsigned_field(field[9] + 4, 2, &year)) {
        return false;
    }
    year += year >= 80 ? 1900 : 2000;
    int elapsed_days = days_since_1970(year, month, day);
    if (elapsed_days < 0) {
        return false;
    }
    const uint32_t second_of_day = whole_seconds(second);
#ifdef K10_GNSS_FIXED
    fix.utc_seconds = (uint32_t)elapsed_days * 86400u + second_of_day;
    fix.utc_milliseconds = second % TIME_SCALE;
#else
    fix.utc_s = elapsed_days * 86400.0 + second;
#endif
    /* 原厂在 0x08019778/7C 保存 RMC 的第 7、8 字段，精度分别为整节、整度。 */
    nmea_value_t value;
    if (parse_value(field[7], strlen(field[7]), 4, &value) && value >= 0 && value < 65536 * VALUE_SCALE) {
        fix.speed_knots = (uint16_t)(value / VALUE_SCALE);
        fix.has_speed = true;
    }
    if (parse_value(field[8], strlen(field[8]), 4, &value) && value >= 0 && value < 360 * VALUE_SCALE) {
        fix.course_deg = (uint16_t)(value / VALUE_SCALE);
        fix.has_course = true;
    }
    /* 已收到 GSA 时沿用原厂的定位状态门控。只输出 RMC 的模块仍可提供 UTC。 */
    if (rx->gsa_dimension && rx->dimension < 2)
        return true;
    rx->fix = fix;
    rx->fix_ms = now_ms;
    rx->rmc_second_of_day = second_of_day;
    rx->valid = true;
    return true;
}

static bool gsa(struct gnss_receiver *rx, const char *field)
{
    if (field[0] < '1' || field[0] > '3' || field[1] != '\0')
        return false;
    rx->gsa_dimension = (uint8_t)(field[0] - '0');
    if (rx->gsa_dimension == 1)
        rx->dimension = 1;
    if (rx->dimension < 2) {
        rx->valid = false;
        rx->gga_valid = false;
    }
    return true;
}

#if K10_FEATURE_APRS
static uint32_t degree_minutes(const char *field)
{
    uint32_t word = 0;
    while (digit(*field))
        word = word * 10u + (unsigned)(*field++ - '0');
    if (*field == '.')
        ++field;
    for (unsigned i = 0; i < 4; ++i) {
        word *= 10u;
        if (digit(*field))
            word += (unsigned)(*field++ - '0');
    }
    return word;
}
#endif

static bool gga(struct gnss_receiver *rx, char *field[], uint32_t now_ms)
{
    unsigned quality;
    if (!unsigned_field(field[6], strlen(field[6]), &quality)) {
        return false;
    }
    if (quality == 0) {
        rx->valid = false;
        rx->gga_valid = false;
        return true;
    }
    if (rx->gsa_dimension == 1)
        return true;
    nmea_time_t second;
    nmea_value_t altitude, geoid;
    if (!utc_second(field[1], &second) || strcmp(field[10], "M") != 0 ||
        strcmp(field[12], "M") != 0 ||
        !parse_value(field[9], strlen(field[9]), 4, &altitude) ||
        !parse_value(field[11], strlen(field[11]), 4, &geoid) ||
        altitude < -1200 * VALUE_SCALE || altitude > 20000 * VALUE_SCALE ||
        geoid < -200 * VALUE_SCALE || geoid > 200 * VALUE_SCALE) {
        return false;
    }
    /* GSA 从 2D 变为 3D 时，在下一句有效 GGA 才发布新维数。 */
    rx->dimension = rx->gsa_dimension;
    /* GGA 的海拔加大地水准面差距得到椭球高，供 WGS84 站点坐标计算。 */
#ifdef K10_GNSS_FIXED
    rx->gga_altitude_e4 = altitude + geoid;
#else
    rx->gga_altitude_m = altitude + geoid;
#endif
#if K10_FEATURE_APRS
    nmea_value_t degrees;
    rx->gga_ns = 0;
    if (coordinate(field[2], field[3], 2, &degrees) && coordinate(field[4], field[5], 3, &degrees)) {
        rx->gga_latitude = degree_minutes(field[2]);
        rx->gga_longitude = degree_minutes(field[4]);
        rx->gga_msl_m = (int16_t)(altitude / VALUE_SCALE);
        rx->gga_ns = *field[3];
        rx->gga_ew = *field[5];
    }
#endif
    rx->gga_ms = now_ms;
    rx->gga_second_of_day = whole_seconds(second);
    rx->gga_valid = true;
    return true;
}

static bool parse_line(struct gnss_receiver *rx, uint32_t now_ms)
{
    char *line = rx->line;
    if (rx->length < 9) {
        return false;
    }
    char *star = line + rx->length - 3;
    int high = hex_digit(star[1]);
    int low = hex_digit(star[2]);
    if (*star != '*' || high < 0 || low < 0) {
        return false;
    }
    unsigned checksum = 0;
    for (const char *p = line + 1; p < star; ++p) {
        checksum ^= (unsigned char)*p;
    }
    if (checksum != (unsigned)(16 * high + low) || line[6] != ',') {
        return false;
    }
    if (memcmp(line + 3, "GSV", 3) == 0) {
        rx->gsv_seen = true;
        return true;
    }
    bool is_rmc = memcmp(line + 3, "RMC", 3) == 0;
    bool is_gga = memcmp(line + 3, "GGA", 3) == 0;
    bool is_gsa = memcmp(line + 3, "GSA", 3) == 0;
    if (!is_rmc && !is_gga && !is_gsa) {
        return false;
    }
    char *field[13] = {line};
    unsigned count = 1;
    *star = '\0';
    for (char *p = line + 6; p < star && count < 13; ++p) {
        if (*p == ',') {
            *p = '\0';
            field[count++] = p + 1;
        }
    }
    /* 部分接收机会在末尾追加字段，截断最后一个所需字段以便按字符串独立解析。 */
    if (count == 13) {
        char *comma = strchr(field[12], ',');
        if (comma) {
            *comma = '\0';
        }
    }
    if (is_rmc && count >= 10) {
        return rmc(rx, field, now_ms);
    }
    if (is_gsa && count >= 3)
        return gsa(rx, field[2]);
    return is_gga && count == 13 && gga(rx, field, now_ms);
}

bool gnss_feed(struct gnss_receiver *rx, char byte, uint32_t now_ms)
{
    if (byte == '$') {
        rx->line[0] = byte;
        rx->length = 1;
    } else if (rx->length) {
        if (byte == '\r' || byte == '\n') {
            bool accepted = parse_line(rx, now_ms);
            rx->length = 0;
            return accepted;
        }
        if (rx->length < sizeof(rx->line) && byte >= ' ' && byte <= '~') {
            rx->line[rx->length++] = byte;
        } else {
            rx->length = 0;
        }
    }
    return false;
}

bool gnss_snapshot(const struct gnss_receiver *rx, uint32_t now_ms, struct gnss_fix *fix)
{
    uint32_t age = now_ms - rx->fix_ms;
    if (!rx->valid || age > GNSS_FIX_MAX_AGE_MS) {
        return false;
    }
    *fix = rx->fix;
    /* 只合并同一 UTC 整秒且三秒内的 RMC/GGA，防止跨轮定位借用旧高度。 */
    if (rx->gga_valid && now_ms - rx->gga_ms <= GNSS_FIX_MAX_AGE_MS &&
        rx->rmc_second_of_day == rx->gga_second_of_day) {
#ifdef K10_GNSS_FIXED
        fix->altitude_e4 = rx->gga_altitude_e4;
#else
        fix->altitude_m = rx->gga_altitude_m;
#endif
        fix->has_altitude = true;
    }
#ifdef K10_GNSS_FIXED
    const uint32_t milliseconds = fix->utc_milliseconds + age;
    fix->utc_seconds += milliseconds / TIME_SCALE;
    fix->utc_milliseconds = milliseconds % TIME_SCALE;
#else
    fix->utc_s += age * 0.001;
#endif
    return true;
}
