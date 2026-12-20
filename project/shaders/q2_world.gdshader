// Lightmapped world / brush model surfaces. Up to four lightstyle layers,
// style values come from a 256x1 texture updated every frame.
shader_type spatial;
render_mode diffuse_lambert, specular_disabled, cull_back;
#include "res://shaders/q2_common.gdshaderinc"

uniform sampler2D albedo_tex : filter_linear_mipmap_anisotropic, repeat_enable;
uniform sampler2D lm0 : filter_linear, repeat_disable;
uniform sampler2D lm1 : filter_linear, repeat_disable;
uniform sampler2D lm2 : filter_linear, repeat_disable;
uniform sampler2D lm3 : filter_linear, repeat_disable;
uniform sampler2D styles : filter_nearest, repeat_disable;
uniform vec2 texsize = vec2(64.0);
uniform float flowing = 0.0;
uniform float overbright = 2.0;

varying vec4 vstyles;

void vertex() {
	vstyles = CUSTOM0;
	if (flowing > 0.5) {
		UV.x += -64.0 * fract(TIME / 40.0);
	}
}

float style_value(float s) {
	if (s > 0.999) return 0.0;
	return texture(styles, vec2((s * 255.0 + 0.5) / 256.0, 0.5)).r;
}

void fragment() {
	vec3 t = min(texture(albedo_tex, UV).rgb * overbright, vec3(1.0));
	vec3 lm = texture(lm0, UV2).rgb * style_value(vstyles.x)
		+ texture(lm1, UV2).rgb * style_value(vstyles.y)
		+ texture(lm2, UV2).rgb * style_value(vstyles.z)
		+ texture(lm3, UV2).rgb * style_value(vstyles.w);
	vec4 f = q2_apply_fog(t * min(lm, vec3(1.0)), VERTEX, INV_VIEW_MATRIX);
	ALBEDO = q2_to_linear(t) * f.a;
	EMISSION = q2_to_linear(f.rgb);
}
