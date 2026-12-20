// Sky faces sample the six skybox images by view direction (Quake space).
shader_type spatial;
render_mode unshaded, cull_disabled;
#include "res://shaders/q2_common.gdshaderinc"

uniform sampler2D sky_rt : filter_linear, repeat_disable;
uniform sampler2D sky_bk : filter_linear, repeat_disable;
uniform sampler2D sky_lf : filter_linear, repeat_disable;
uniform sampler2D sky_ft : filter_linear, repeat_disable;
uniform sampler2D sky_up : filter_linear, repeat_disable;
uniform sampler2D sky_dn : filter_linear, repeat_disable;
uniform vec3 cam_q2;
uniform float sky_rotate = 0.0;     // degrees/second, or a fixed angle when !sky_autorotate
uniform bool sky_autorotate = true;
uniform vec3 sky_axis = vec3(0.0, 0.0, 1.0);
uniform float time = 0.0;
uniform float overbright = 2.0;

varying vec3 q2pos;

void vertex() {
	q2pos = VERTEX;
}

vec3 rotate_axis(vec3 v, vec3 k, float a) {
	return v * cos(a) + cross(k, v) * sin(a) + k * dot(k, v) * (1.0 - cos(a));
}

void fragment() {
	vec3 d = q2pos - cam_q2;
	if (sky_rotate != 0.0 && length(sky_axis) > 0.0) {
		d = rotate_axis(d, normalize(sky_axis), -radians(sky_autorotate ? sky_rotate * time : sky_rotate));
	}
	vec3 a = abs(d);
	vec2 st;
	vec3 c;
	if (a.x >= a.y && a.x >= a.z) {
		if (d.x > 0.0) { st = vec2(-d.y, d.z) / a.x; c = texture(sky_rt, vec2(st.x + 1.0, 1.0 - st.y) * 0.5).rgb; }
		else           { st = vec2( d.y, d.z) / a.x; c = texture(sky_lf, vec2(st.x + 1.0, 1.0 - st.y) * 0.5).rgb; }
	} else if (a.y >= a.z) {
		if (d.y > 0.0) { st = vec2( d.x, d.z) / a.y; c = texture(sky_bk, vec2(st.x + 1.0, 1.0 - st.y) * 0.5).rgb; }
		else           { st = vec2(-d.x, d.z) / a.y; c = texture(sky_ft, vec2(st.x + 1.0, 1.0 - st.y) * 0.5).rgb; }
	} else {
		if (d.z > 0.0) { st = vec2(-d.y, -d.x) / a.z; c = texture(sky_up, vec2(st.x + 1.0, 1.0 - st.y) * 0.5).rgb; }
		else           { st = vec2(-d.y,  d.x) / a.z; c = texture(sky_dn, vec2(st.x + 1.0, 1.0 - st.y) * 0.5).rgb; }
	}
	if (q2_fog_sky > 0.0) c = mix(c, q2_fog.rgb, q2_fog_sky);
	ALBEDO = q2_to_linear(c);
}
