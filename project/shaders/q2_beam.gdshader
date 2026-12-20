// RF_BEAM lasers (target_laser etc.): a camera-facing ribbon from beam_start to
// beam_end, all in Quake units (the instance transform is the Q2 root). Vanilla
// draws a flat 0.3-alpha palette-coloured box; this keeps the colour and width
// but renders a white-hot core inside a soft halo with energy running along it.
shader_type spatial;
render_mode unshaded, cull_disabled, blend_add, depth_draw_never, shadows_disabled, fog_disabled;
#include "res://shaders/q2_common.gdshaderinc"

instance uniform vec3 beam_start;
instance uniform vec3 beam_end;
instance uniform float beam_width = 4.0;  // vanilla diameter (s.frame)
instance uniform vec4 beam_color = vec4(1.0, 0.1, 0.1, 1.0);  // gamma-space palette colour
uniform float halo_scale = 5.0;  // ribbon width / beam diameter

varying float v_along;   // Quake units from the start
varying float v_across;  // -1..1 across the ribbon

void vertex() {
	vec3 cam = (inverse(MODEL_MATRIX) * vec4(CAMERA_POSITION_WORLD, 1.0)).xyz;
	vec3 d = beam_end - beam_start;
	float len = max(length(d), 0.001);
	vec3 axis = d / len;
	vec3 p = beam_start + d * UV.x;
	vec3 side = cross(axis, cam - p);
	float sl = length(side);
	side = sl > 1e-4 ? side / sl : vec3(0.0, 0.0, 1.0);
	float across = UV.y * 2.0 - 1.0;
	VERTEX = p + side * across * beam_width * 0.5 * halo_scale;
	v_along = UV.x * len;
	v_across = across;
}

void fragment() {
	float a = abs(v_across);
	float core_edge = 1.0 / halo_scale;  // the beam's real diameter
	float core = 1.0 - smoothstep(core_edge * 0.2, core_edge, a);
	float halo = exp(-a * a * 7.0) * (1.0 - a);
	float t = TIME;
	// two interfering wave trains running along the beam, plus fast shimmer
	float bands = 0.6 + 0.4 * sin(v_along * 0.11 - t * 23.0) * sin(v_along * 0.027 + t * 8.0);
	float shimmer = 0.85 + 0.15 * sin(t * 61.0 + v_along * 0.45);
	vec3 col = q2_to_linear(beam_color.rgb);
	vec3 hot = mix(col, vec3(1.0), 0.7);
	ALBEDO = col * halo * bands * 1.1 + hot * core * shimmer * 1.6;
	ALPHA = 1.0;
}
