// SP2 sprites: camera-facing quads sized in Quake units.
shader_type spatial;
render_mode unshaded, cull_disabled, blend_mix, depth_draw_never;
#include "res://shaders/q2_common.gdshaderinc"

uniform sampler2D skin : filter_linear, repeat_disable;
instance uniform vec2 sprite_size = vec2(32.0);
instance uniform vec2 sprite_origin = vec2(16.0);
instance uniform float alpha = 1.0;

void vertex() {
	vec4 center = MODELVIEW_MATRIX * vec4(0.0, 0.0, 0.0, 1.0);
	float s = length(MODELVIEW_MATRIX[0].xyz);
	vec2 off = vec2((VERTEX.x + 0.5) * sprite_size.x - sprite_origin.x,
					(VERTEX.y + 0.5) * sprite_size.y - sprite_origin.y);
	POSITION = PROJECTION_MATRIX * (center + vec4(off * s, 0.0, 0.0));
}

void fragment() {
	vec4 t = texture(skin, UV);
	ALBEDO = q2_to_linear(t.rgb);
	ALPHA = t.a * alpha;
}
