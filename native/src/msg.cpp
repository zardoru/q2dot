#include "msg.h"
#include "q2/anorms.h"

void MsgWriter::dir(const vec3_t d) {
    int best = 0;
    float bestd = 0;
    if (d) {
        for (int i = 0; i < NUMVERTEXNORMALS; i++) {
            float v = DotProduct(d, bytedirs[i]);
            if (v > bestd) { bestd = v; best = i; }
        }
    }
    byte_(best);
}

void MsgReader::dir(vec3_t d) {
    int b = byte_();
    if (b < 0 || b >= NUMVERTEXNORMALS) { VectorClear(d); return; }
    VectorCopy(bytedirs[b], d);
}
