// Quake II colour math is done in gamma space (like the original renderer)
// and converted to linear for Godot's pipeline at the end.
vec3 q2_to_linear(vec3 c) {
	c = clamp(c, vec3(0.0), vec3(1.0));
	return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(vec3(0.04045), c));
}

// Rerelease fog (svc_fog), as q2repro's GL shaders do it, in Quake units and
// gamma space. Values are set every frame by the renderer.
global uniform vec4 q2_fog;          // rgb, a = density / 64 (0 = off)
global uniform float q2_fog_sky;     // sky mix factor
global uniform vec4 q2_hfog_start;   // rgb, a = start distance (height)
global uniform vec4 q2_hfog_end;     // rgb, a = end distance (height)
global uniform vec2 q2_hfog;         // density, falloff (either 0 = off)
global uniform vec3 q2_vieworg;      // Quake units
global uniform mat4 q2_from_world;   // Godot world -> Quake units

// returns the fogged colour in rgb and how much of the original survives in a
// (to scale lighting that is added outside the colour, like dynamic lights)
vec4 q2_apply_fog(vec3 c, vec3 view_vertex, mat4 inv_view) {
	float keep = 1.0;
	float frag_depth = -view_vertex.z * 32.0;
	if (q2_fog.a > 0.0) {
		float d = q2_fog.a * frag_depth;
		float fog = 1.0 - exp(-(d * d));
		c = mix(c, q2_fog.rgb, fog);
		keep *= 1.0 - fog;
	}
	if (q2_hfog.x > 0.0 && q2_hfog.y > 0.0) {
		// q2repro: "this is very broken. but that's how it is in re-release."
		vec3 wp = (q2_from_world * (inv_view * vec4(view_vertex, 1.0))).xyz;
		float dir_z = normalize(wp - q2_vieworg).z;
		float s = sign(dir_z);
		dir_z += 0.00001 * (1.0 - s * s);
		float eye = q2_vieworg.z - q2_hfog_start.a;
		float pos = wp.z - q2_hfog_start.a;
		float density = (exp(-q2_hfog.y * eye) - exp(-q2_hfog.y * pos)) / (q2_hfog.y * dir_z);
		float extinction = 1.0 - clamp(exp(-density), 0.0, 1.0);
		float fraction = clamp((pos - q2_hfog_start.a) / (q2_hfog_end.a - q2_hfog_start.a), 0.0, 1.0);
		vec3 fog_color = mix(q2_hfog_start.rgb, q2_hfog_end.rgb, fraction) * extinction;
		float fog = (1.0 - exp(-(q2_hfog.x * frag_depth))) * extinction;
		c = mix(c, fog_color, fog);
		keep *= 1.0 - fog;
	}
	return vec4(c, keep);
}
