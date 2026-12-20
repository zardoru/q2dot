#pragma once
#include "q2/q2types.h"
#include <vector>
#include <string>
#include <stdint.h>

// Byte message buffer with Quake II encodings.
struct MsgWriter {
    std::vector<uint8_t> data;
    void clear() { data.clear(); }
    void byte_(int c) { data.push_back((uint8_t)c); }
    void char_(int c) { data.push_back((uint8_t)(int8_t)c); }
    void short_(int c) { int16_t v = (int16_t)c; append(&v, 2); }
    void long_(int c) { int32_t v = c; append(&v, 4); }
    void float_(float f) { append(&f, 4); }
    void string(const char *s) { append(s, strlen(s) + 1); }
    void pos(const vec3_t p) { for (int i = 0; i < 3; i++) short_((int)(p[i] * 8)); }
    void angle(float f) { byte_((int)(f * 256 / 360) & 255); }
    void angle16(float f) { short_(ANGLE2SHORT(f)); }
    void dir(const vec3_t d);
    void append(const void *p, size_t n) { data.insert(data.end(), (const uint8_t *)p, (const uint8_t *)p + n); }
};

struct MsgReader {
    const uint8_t *data = nullptr;
    size_t size = 0, pos = 0;
    bool bad = false;
    MsgReader() {}
    MsgReader(const uint8_t *d, size_t n) : data(d), size(n) {}
    bool eof() const { return pos >= size; }
    int byte_() { if (pos + 1 > size) { bad = true; pos = size; return -1; } return data[pos++]; }
    int char_() { if (pos + 1 > size) { bad = true; pos = size; return -1; } return (int8_t)data[pos++]; }
    int short_() { int16_t v = 0; read(&v, 2); return v; }
    int ushort_() { uint16_t v = 0; read(&v, 2); return v; }
    int long_() { int32_t v = 0; read(&v, 4); return v; }
    float float_() { float v = 0; read(&v, 4); return v; }
    std::string string() {
        std::string s;
        while (pos < size) { char c = (char)data[pos++]; if (!c) return s; s += c; }
        bad = true;
        return s;
    }
    void pos3(vec3_t p) { for (int i = 0; i < 3; i++) p[i] = short_() * 0.125f; }
    float angle() { return char_() * (360.0f / 256); }
    float angle16() { return SHORT2ANGLE(short_()); }
    void dir(vec3_t d);
    void read(void *out, size_t n) {
        if (pos + n > size) { bad = true; pos = size; memset(out, 0, n); return; }
        memcpy(out, data + pos, n);
        pos += n;
    }
};
