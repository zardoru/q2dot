// Underwater view warp (q2repro gl_waterwarp: tc += 0.0025 * sin(tc.ts * 10pi + time)).
// Drawn full-screen between the 3D view and the HUD while RDF_UNDERWATER is set.
shader_type canvas_item;

uniform sampler2D screen_tex : hint_screen_texture, filter_linear, repeat_disable;
uniform float time = 0.0;

void fragment() {
	vec2 tc = SCREEN_UV;
	tc += 0.0025 * sin(tc.yx * (3.14159265 * 10.0) + time);
	COLOR = texture(screen_tex, tc);
}
