// Particles: MultiMesh of camera-facing quads; colour/alpha per instance.
shader_type spatial;
render_mode unshaded, cull_disabled, blend_mix, depth_draw_never, shadows_disabled;
#include "res://shaders/q2_common.gdshaderinc"

varying vec4 pcolor;

void vertex() {
	vec4 center = MODELVIEW_MATRIX * vec4(0.0, 0.0, 0.0, 1.0);
	float s = length(MODELVIEW_MATRIX[0].xyz);
	POSITION = PROJECTION_MATRIX * (center + vec4(VERTEX.xy * s, 0.0, 0.0));
	pcolor = COLOR;
}

void fragment() {
	float d = length(UV - vec2(0.5)) * 2.0;
	float a = 1.0 - smoothstep(0.6, 1.0, d);
	ALBEDO = q2_to_linear(pcolor.rgb);
	ALPHA = pcolor.a * a;
}
