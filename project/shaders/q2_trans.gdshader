// SURF_TRANS33 / SURF_TRANS66 surfaces (optionally warped). No lightmap.
shader_type spatial;
render_mode unshaded, cull_back, blend_mix, depth_draw_never;
#include "res://shaders/q2_common.gdshaderinc"

uniform sampler2D albedo_tex : filter_linear_mipmap, repeat_enable;
uniform vec2 texsize = vec2(64.0);
uniform float alpha = 0.66;
uniform float warp = 0.0;
uniform float flowing = 0.0;
uniform float overbright = 2.0;

void fragment() {
	vec2 uv = UV;
	if (warp > 0.5) {
		float scroll = flowing > 0.5 ? -64.0 * fract(TIME * 0.5) : 0.0;
		float s = UV.x + 8.0 * sin(UV.y * 0.125 + TIME) + scroll;
		float t = UV.y + 8.0 * sin(UV.x * 0.125 + TIME);
		uv = vec2(s, t) / 64.0;
	} else if (flowing > 0.5) {
		uv.x += -64.0 * fract(TIME / 40.0);
	}
	ALBEDO = q2_to_linear(q2_apply_fog(texture(albedo_tex, uv).rgb, VERTEX, INV_VIEW_MATRIX).rgb);
	ALPHA = alpha;
}
