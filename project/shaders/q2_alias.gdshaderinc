// MD2 vertex animation: positions/normals for every frame live in float
// textures (x = vertex index, y = frame); instance uniforms pick the frames.
#include "res://shaders/q2_common.gdshaderinc"

uniform sampler2D skin : filter_linear_mipmap, repeat_enable;
uniform sampler2D vat_pos : filter_nearest, repeat_disable;
uniform sampler2D vat_nrm : filter_nearest, repeat_disable;
uniform int numframes = 1;
instance uniform float frame = 0.0;
instance uniform float oldframe = 0.0;
instance uniform float backlerp = 0.0;
instance uniform vec4 light = vec4(1.0);
instance uniform float alpha = 1.0;
instance uniform vec4 shell_color = vec4(0.0);
instance uniform float depthhack = 0.0;

varying vec3 shade;

void vertex() {
	int idx = int(UV2.x + 0.5);
	int f1 = clamp(int(frame + 0.5), 0, numframes - 1);
	int f0 = clamp(int(oldframe + 0.5), 0, numframes - 1);
	vec3 p1 = texelFetch(vat_pos, ivec2(idx, f1), 0).xyz;
	vec3 p0 = texelFetch(vat_pos, ivec2(idx, f0), 0).xyz;
	vec3 n1 = texelFetch(vat_nrm, ivec2(idx, f1), 0).xyz * 2.0 - 1.0;
	vec3 n0 = texelFetch(vat_nrm, ivec2(idx, f0), 0).xyz * 2.0 - 1.0;
	vec3 n = normalize(mix(n1, n0, backlerp));
	VERTEX = mix(p1, p0, backlerp);
#ifdef SHELL
	VERTEX += n * 4.0;
#endif
	NORMAL = n;
	// approximation of the shadedots table: brighter facing a fixed light
	float d = dot(n, normalize(vec3(-0.5, 0.25, 1.0)));
	shade = light.rgb * (0.85 + 0.85 * max(d, 0.0));
	// Writing POSITION anywhere makes Godot use it unconditionally, so always compute it.
	POSITION = PROJECTION_MATRIX * (MODELVIEW_MATRIX * vec4(VERTEX, 1.0));
	if (depthhack > 0.5) {
		// view weapon: squeeze depth toward the near plane (reverse-Z) so it never clips into walls
		POSITION.z = POSITION.w - (POSITION.w - POSITION.z) * 0.3;
	}
}

void fragment() {
#ifdef SHELL
	ALBEDO = q2_to_linear(shell_color.rgb);
	ALPHA = alpha;
#else
	vec4 t = texture(skin, UV);
	// vanilla never alpha-tests alias skins (index 255 is flood-filled away)
	vec3 tc = min(t.rgb * 2.0, vec3(1.0));
	vec4 f = q2_apply_fog(tc * shade * 0.5, VERTEX, INV_VIEW_MATRIX);
	ALBEDO = q2_to_linear(tc) * 0.5 * f.a;
	EMISSION = q2_to_linear(f.rgb);
#ifdef TRANSLUCENT
	ALPHA = alpha;
#endif
#endif
}
