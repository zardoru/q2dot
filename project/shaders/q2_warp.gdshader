// SURF_WARP (water, lava, slime): per-pixel version of the classic turbulence.
shader_type spatial;
render_mode unshaded, cull_back;
#include "res://shaders/q2_common.gdshaderinc"

uniform sampler2D albedo_tex : filter_linear_mipmap, repeat_enable;
uniform vec2 texsize = vec2(64.0);
uniform float flowing = 0.0;
uniform float overbright = 2.0;

void fragment() {
	vec2 st = UV;  // raw texel coordinates
	float scroll = flowing > 0.5 ? -64.0 * fract(TIME * 0.5) : 0.0;
	float s = st.x + 8.0 * sin(st.y * 0.125 + TIME) + scroll;
	float t = st.y + 8.0 * sin(st.x * 0.125 + TIME);
	ALBEDO = q2_to_linear(q2_apply_fog(texture(albedo_tex, vec2(s, t) / 64.0).rgb, VERTEX, INV_VIEW_MATRIX).rgb);
}
