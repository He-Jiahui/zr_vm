#include "runtime.h"

int64_t swarm_now(void) { return (int64_t)zrg_now_us(); }
int64_t swarm_zone_begin(int64_t id) { return zrg_zone_begin((uint32_t)id); }
int64_t swarm_zone_end(int64_t id) { return zrg_zone_end((uint32_t)id); }
int64_t swarm_begin(int64_t frame, double x, double y) {
    zrg_begin_frame(frame);
    return zrg_camera((float)x, (float)y);
}
int64_t swarm_sprite(double x, double y, double size, int64_t color) {
    return zrg_sprite((ZrgSprite){(float)x, (float)y, (float)size, 0.0f, (uint32_t)color});
}
int64_t swarm_end(void) { return zrg_end_frame(); }
int64_t swarm_hash(void) { return zrg_snapshot(""); }
int64_t swarm_hosted(void) { return zrg_is_host_driven(); }