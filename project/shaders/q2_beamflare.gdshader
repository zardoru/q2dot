// Glow at a laser's ends: a camera-facing flare with slowly turning rays.
shader_type spatial;
render_mode unshaded, cull_disabled, blend_add, depth_draw_never, shadows_disabled, fog_disabled;
#include "res://shaders/q2_common.gdshaderinc"

instance uniform float flare_size = 24.0;  // Quake units
instance uniform vec4 beam_color = vec4(1.0, 0.1, 0.1, 1.0);
instance uniform float spin = 1.0;

void vertex() {
	vec4 center = MODELVIEW_MATRIX * vec4(0.0, 0.0, 0.0, 1.0);
	float s = length(MODELVIEW_MATRIX[0].xyz);
	// pull toward the camera so the flare doesn't sink into the surface it sits on
	float dist = length(center.xyz);
	center.xyz -= center.xyz / max(dist, 1e-4) * min(flare_size * 0.5 * s, dist * 0.5);
	POSITION = PROJECTION_MATRIX * (center + vec4(VERTEX.xy * flare_size * s, 0.0, 0.0));
}

void fragment() {
	vec2 p = UV * 2.0 - 1.0;
	float r = length(p);
	float ang = atan(p.y, p.x);
	float t = TIME * spin;
	float glow = exp(-r * r * 9.0);
	float core = exp(-r * r * 80.0);
	float rays = pow(abs(cos(ang * 3.0 + t * 1.7)), 30.0) + 0.6 * pow(abs(cos(ang * 2.0 - t * 1.1 + 0.5)), 40.0);
	rays *= exp(-r * 3.5) * (1.0 - smoothstep(0.6, 1.0, r));
	float flicker = 0.85 + 0.15 * sin(TIME * 47.0 + spin * 3.0);
	vec3 col = q2_to_linear(beam_color.rgb);
	ALBEDO = (col * (glow * 0.9 + rays * 0.9) + mix(col, vec3(1.0), 0.8) * core * 1.4) * flicker;
	ALPHA = 1.0;
}
